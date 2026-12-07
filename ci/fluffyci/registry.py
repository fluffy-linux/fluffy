"""The binary cache's registry (an OCI registry, ghcr.io/fluffy-linux/sw),
read through its HTTP API, and GitHub's packages API, which lists and
deletes its versions.  A token is read from its file and only ever sent in
a header."""
import base64
import datetime
import hashlib
import json
import os
import re
import shutil
import subprocess
import time
import urllib.error
import urllib.parse
import urllib.request

from . import fatal, log

GITHUB = "https://api.github.com"
# A recipe's tags in the cache, all named by its recipe checksum: the
# checksum alone, its image vetted, and CI's own, the checksum with the
# suffix of a kind (see ci/cache.py).
TAG_KINDS = ("built", "checked", "tree")
BLOB_TRIES = 3  # fetches of a blob before giving up: one can end short with HTTP 200
MANIFEST_TYPES = ", ".join([
    "application/vnd.oci.image.manifest.v1+json",
    "application/vnd.oci.image.index.v1+json",
    "application/vnd.docker.distribution.manifest.v2+json",
    "application/vnd.docker.distribution.manifest.list.v2+json"])


def recipe_tag(recipe, kind=None):
    """The tag of the recipe checksum recipe: vetted, or of kind."""
    assert kind is None or kind in TAG_KINDS, kind
    return recipe if kind is None else f"{recipe}.{kind}"


def epoch(s):
    if not s:
        return None
    try:
        return int(datetime.datetime.fromisoformat(s.replace("Z", "+00:00")).timestamp())
    except ValueError:
        return None


def request(url, headers, method="GET", *, what, into=None):
    """(status, headers, body); what, the caller, names it in the log;
    into, a file open for writing: a 200's body is written there in
    chunks, not held (body is then empty).  Network errors and 5xx are
    retried with a growing delay, 6 tries in all; rate limits (403 or 429 with
    Retry-After, or with no requests left) are waited out, however often;
    a request with few left waits for the window's reset before the
    next."""
    delay, failures = 5, 0
    while True:
        req = urllib.request.Request(url, method=method, headers=headers)
        try:
            with urllib.request.urlopen(req, timeout=60) as r:
                status, h, body = r.status, r.headers, b""
                if into is None or status != 200:
                    body = r.read()
                else:
                    into.seek(0)
                    into.truncate()
                    shutil.copyfileobj(r, into, 1 << 20)
        except urllib.error.HTTPError as e:
            status, h, body = e.code, e.headers, e.read()
        except (urllib.error.URLError, OSError) as e:
            status, h, body = None, {}, str(e).encode()
        remaining, reset = h.get("x-ratelimit-remaining"), h.get("x-ratelimit-reset")
        secondary = b"secondary rate limit" in body
        if status in (403, 429) and (h.get("retry-after") or remaining == "0" or secondary):
            # GitHub: without Retry-After, a secondary limit is waited out
            # for at least a minute.
            wait = int(h.get("retry-after") or 0) or (
                max(1, int(reset or 0) - int(time.time()) + 5) if remaining == "0" else 60)
            log(f"{what}: rate limited ({method} {urllib.parse.urlsplit(url).path}): waiting {wait} s")
            time.sleep(min(wait, 3700))
            continue
        if status is None or status >= 500:
            failures += 1
            if failures >= 6:
                return status or 0, h, body
            log(f"{what}: {method} {urllib.parse.urlsplit(url).path}: {status or body.decode(errors='replace')}; again in {delay} s")
            time.sleep(delay)
            delay = min(delay * 2, 300)
            continue
        if remaining is not None and reset and int(remaining) < 10:
            wait = max(0, int(reset) - int(time.time()) + 5)
            log(f"{what}: {remaining} requests left: waiting {wait} s for the rate limit's reset")
            time.sleep(min(wait, 3700))
        return status, h, body


class Registry:
    """A repository of the registry, e.g. ghcr.io/fluffy-linux/sw, for
    what (its caller, named in the log): read with the token in the file
    token_file (fluffy:TOKEN), or anonymously without one; pushed and
    tagged with oras, and its versions listed and deleted through GitHub's
    API, with that token."""

    def __init__(self, name, token_file, *, what):
        self.name, self.token_file, self.what = name, token_file, what
        self.host, self.repo = name.split("/", 1)
        self.token = open(token_file).read().strip() if token_file else None
        self.bearer = None

    def auth(self):
        h = {}
        if self.token:
            h["Authorization"] = "Basic " + base64.b64encode(b"fluffy:" + self.token.encode()).decode()
        status, _, body = request(f"https://{self.host}/token?scope=repository:{self.repo}:pull&service={self.host}",
                                  h, what=self.what)
        if status != 200:
            fatal(f"{self.what}: no registry token (HTTP {status})")
        self.bearer = json.loads(body)["token"]

    def get(self, path, accept=None, into=None):
        for again in (True, False):
            if self.bearer is None:
                self.auth()
            h = {"Authorization": "Bearer " + self.bearer}
            if accept:
                h["Accept"] = accept
            status, hd, body = request(f"https://{self.host}/v2/{self.repo}/{path}", h, what=self.what, into=into)
            if status == 401 and again:
                self.bearer = None
                continue
            return status, hd, body

    def tags(self):
        out, path = [], "tags/list?n=1000"
        while path:
            status, h, body = self.get(path)
            if status != 200:
                fatal(f"{self.what}: GET tags/list: HTTP {status}")
            out += json.loads(body).get("tags") or []
            m = re.search(r'<[^>]*/tags/(list\?[^>]*)>;\s*rel="next"', h.get("link") or "")
            path = m and "tags/" + m.group(1)
        return out

    def manifest(self, ref):
        """(digest, manifest) of a tag or digest; fatal unless found."""
        status, h, body = self.get(f"manifests/{ref}", MANIFEST_TYPES)
        if status != 200:
            fatal(f"{self.what}: GET manifest {ref}: HTTP {status}")
        return "sha256:" + hashlib.sha256(body).hexdigest(), json.loads(body)

    def blob(self, digest, path):
        """The blob digest (sha256:...) into the file path, through
        path.part, never held whole (a tree can be gigabytes); fatal unless
        it is that blob.  Fetched again, up to BLOB_TRIES in all, when what
        came is not: a download can end short with HTTP 200 (build 266's
        check-gcc, its tree fetched while a build's every check started at
        once), and one not the blob is never kept."""
        part = path + ".part"
        for tried in range(1, BLOB_TRIES + 1):
            with open(part, "wb") as f:
                status, _, _ = self.get(f"blobs/{digest}", into=f)
            with open(part, "rb") as f:
                got = "sha256:" + hashlib.file_digest(f, "sha256").hexdigest()
            if status == 200 and got == digest:
                os.replace(part, path)
                return
            os.remove(part)
            log(f"{self.what}: blob {digest}: HTTP {status}, {'its digest' if got == digest else got} "
                f"(try {tried} of {BLOB_TRIES})")
            if tried < BLOB_TRIES:
                time.sleep(10 * tried)
        fatal(f"{self.what}: could not fetch a good blob {digest} in {BLOB_TRIES} tries")

    def digest(self, tag):
        """The image a tag names, the digest of its manifest's first layer
        (the squashfs; a world's fstab), or None when the registry has no
        such tag; fatal on any other answer."""
        status, _, body = self.get(f"manifests/{tag}", "application/vnd.oci.image.manifest.v1+json")
        if status == 404:
            return None
        if status != 200:
            fatal(f"{self.what}: GET manifest {tag}: HTTP {status}")
        layers = json.loads(body).get("layers") or []
        digest = layers[0].get("digest", "") if layers else ""
        if not re.fullmatch(r"sha256:[0-9a-f]{64}", digest):
            fatal(f"{self.what}: {tag} has no layer")
        return digest.removeprefix("sha256:")

    def there(self, tag, want):
        """Whether tag is there already, as the image want (sha256 hex):
        then nothing is to be pushed.  A tag never moves: tag naming
        another image is fatal, unless want is None (a tree, which isn't
        reproducible: any is kept)."""
        d = self.digest(tag)
        if d and want and d != want:
            fatal(f"{self.what}: {tag} is there already as {d}, not {want}: a tag never moves")
        return bool(d)

    def tag(self, src, dst, want):
        """The version src names, the image want, tagged dst too, unless
        dst is there already (there: as that image, or fatal); whether dst
        is that image now."""
        if self.there(dst, want):
            log(f"{dst} is there already")
            return True
        return self.oras(["tag", f"{self.name}:{src}", dst])

    def oras(self, args, cwd=None):
        """oras ARGS as fluffy, the token on its stdin; True when it
        worked."""
        with open(self.token_file) as tok:
            return subprocess.run(["oras", *args[:1], "--password-stdin", "-u", "fluffy", *args[1:]],
                                  stdin=tok, stdout=subprocess.DEVNULL, cwd=cwd).returncode == 0

    def github(self, path, method="GET"):
        """GitHub's API at path, with the token."""
        return request(GITHUB + path, {
            "Authorization": "Bearer " + self.token,
            "Accept": "application/vnd.github+json",
            "X-GitHub-Api-Version": "2022-11-28"}, method, what=self.what)
