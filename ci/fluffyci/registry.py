"""The binary cache's registry (an OCI registry, ghcr.io/fluffy-linux/sw),
read through its HTTP API, and GitHub's packages API, which lists and
deletes its versions, both with curl (request), as common.sh's registry
client reads it.  A token is read from its file and only ever sent in a
header, given to curl on its stdin: never on a command line (/proc) or
in the environment."""
import base64
import contextlib
import datetime
import hashlib
import json
import os
import re
import shutil
import subprocess
import tempfile
import time
import urllib.parse

from . import fatal, log

GITHUB = "https://api.github.com"
# A recipe's tags in the cache, all named by its recipe checksum: the
# checksum alone, its image vetted, and CI's own, the checksum with the
# suffix of a kind (see ci/cache.py).  A part's image (PARTS: one recipe,
# several packages) is the checksum's too, with -PART: vetted, or .built
# (its recipe's one tree and one CHECK are the recipe's own tags').
TAG_KINDS = ("built", "checked", "tree")
# A part's name, as swbuild takes it (recipe_parts_read).
PART = r"[a-zA-Z][a-zA-Z0-9-]*"
TRIES = 6  # tries of a request on any error but an HTTP answer: curl's, a blob's request's
MANIFEST_TYPES = ", ".join([
    "application/vnd.oci.image.manifest.v1+json",
    "application/vnd.oci.image.index.v1+json",
    "application/vnd.docker.distribution.manifest.v2+json",
    "application/vnd.docker.distribution.manifest.list.v2+json"])


def recipe_tag(recipe, kind=None, part=None):
    """The tag of the recipe checksum recipe: vetted, or of kind; with
    part, its part's image's (as swbuild's pkg_tag names it)."""
    assert kind is None or kind in TAG_KINDS, kind
    assert part is None or re.fullmatch(PART, part), part
    name = recipe if part is None else f"{recipe}-{part}"
    return name if kind is None else f"{name}.{kind}"


def cache_tag(branch, arch, mode, name):
    """The moving tag of the compile cache of name's builds on branch, of
    arch and mode (cross, native): ci/cache.py moves it at the end of each,
    ci/gc.py keeps it while a kept world has name."""
    return f"cache.{branch}.{arch}.{mode}.{name}"


def epoch(s):
    if not s:
        return None
    try:
        return int(datetime.datetime.fromisoformat(s.replace("Z", "+00:00")).timestamp())
    except ValueError:
        return None


def quoted(s):
    """s as a curl config file's double-quoted string."""
    return '"' + s.replace("\\", "\\\\").replace('"', '\\"') + '"'


def response_headers(path):
    """The headers of the last response curl dumped into path (one block
    each answer, a redirect's or a retry's before it), by lowercase name."""
    with open(path, "rb") as f:
        blocks = [b for b in f.read().decode("latin-1").split("\r\n\r\n") if b.strip()]
    h = {}
    for line in (blocks[-1].split("\r\n")[1:] if blocks else []):
        name, sep, value = line.partition(":")
        if sep:
            h[name.strip().lower()] = value.strip()
    return h


def request(url, headers, method="GET", *, what, into=None):
    """(status, headers, body) of an HTTP request, made by curl, its headers
    (a token among them) in its config on stdin; what, the caller, names
    it in the log; headers, the response's by lowercase name.  curl tries
    it TRIES times in all (--retry) on any error but an HTTP answer (a
    connection lost, refused or stalled for a minute, a body cut short),
    and on HTTP 408, 429 and 5xx; one that still fails is status 0.

    into, a path: the body written there and not held (body is then
    empty), and any answer but a 2xx an error (--fail).  Its tries are
    this function's, each curl resuming where the file ends (--continue-at
    -), so that a blob of gigabytes cut short isn't fetched again from its
    start: curl's own --retry (8.5) starts again from the first byte
    ("Throwing away N bytes").  A server that won't resume (curl's 33)
    starts it again.  A minute below 1 MB/s ends a try too (a runner has
    40 as a rule): a connection now and then crawls for its whole life,
    and the next one doesn't (build 384: GCC's source, 22 minutes; 26 s
    for every other job).  The last try takes what it gets.

    Python waits out GitHub's rate limits alone (403 or 429 with
    Retry-After, or with no requests left), however often; a request with
    few left waits for the window's reset before the next."""
    tried = 0
    while True:
        tried += 1
        with tempfile.TemporaryDirectory() as d:
            dump, out = os.path.join(d, "headers"), into or os.path.join(d, "body")
            slowest = 1_000_000 if into and tried < TRIES else 1
            args = ["curl", "--config", "-", "--silent", "--show-error", "--location",
                    "--connect-timeout", "30", "--speed-limit", str(slowest), "--speed-time", "60",
                    "--dump-header", dump, "--output", out, "--write-out", "%{http_code}"]
            if method != "GET":
                args += ["--request", method]
            if into:
                args += ["--fail", "--continue-at", "-"]
            else:
                args += ["--retry", str(TRIES - 1), "--retry-all-errors"]
            config = "".join(f"header = {quoted(f'{k}: {v}')}\n" for k, v in headers.items())
            r = subprocess.run(args + ["--url", url], input=config.encode(), stdout=subprocess.PIPE)
            code = int(r.stdout or 0)
            # An answer curl took whole, or an error's (--fail: no body).
            status = code if r.returncode == 0 or code >= 400 else 0
            h = response_headers(dump) if os.path.exists(dump) else {}
            body = b""
            if not into and os.path.exists(out):
                with open(out, "rb") as f:
                    body = f.read()
        path = urllib.parse.urlsplit(url).path
        if into and (status == 0 or status in (408, 500, 502, 503, 504)) and tried < TRIES:
            if r.returncode == 33 and os.path.exists(into):
                os.remove(into)
            log(f"{what}: {method} {path}: curl {r.returncode}, HTTP {code}: again in {2 ** tried} s, "
                f"from byte {os.path.getsize(into) if os.path.exists(into) else 0}")
            time.sleep(2 ** tried)
            continue
        remaining, reset = h.get("x-ratelimit-remaining"), h.get("x-ratelimit-reset")
        secondary = b"secondary rate limit" in body
        if status in (403, 429) and (h.get("retry-after") or remaining == "0" or secondary):
            # GitHub: without Retry-After, a secondary limit is waited out
            # for at least a minute.
            wait = int(h.get("retry-after") or 0) or (
                max(1, int(reset or 0) - int(time.time()) + 5) if remaining == "0" else 60)
            log(f"{what}: rate limited ({method} {path}): waiting {wait} s")
            time.sleep(min(wait, 3700))
            continue
        if status == 0:
            log(f"{what}: {method} {path}: curl failed ({r.returncode}) {TRIES} times")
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
        """The registry's answer to GET path (request's), with a bearer
        token, got again once when it has expired (401)."""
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
        path.part, never held whole (a tree can be gigabytes), resumed
        where a transfer was cut short (request's into); fatal unless it is
        that blob, and then nothing is kept."""
        part = path + ".part"
        if os.path.exists(part):
            os.remove(part)
        status, _, _ = self.get(f"blobs/{digest}", into=part)
        got = None
        # (206: the end of a transfer resumed.)
        if status in (200, 206) and os.path.exists(part):
            with open(part, "rb") as f:
                got = "sha256:" + hashlib.file_digest(f, "sha256").hexdigest()
        if got != digest:
            if os.path.exists(part):
                os.remove(part)
            fatal(f"{self.what}: could not fetch the blob {digest} (HTTP {status}{', got ' + got if got else ''})")
        os.replace(part, path)

    @contextlib.contextmanager
    def mounted(self, line, at):
        """The package of the fstab line line (fluffyci.fstab's), at the
        directory at, which must not be there, for as long as a with
        lasts: its image fetched by the sha256 the line names (blob) and
        mounted read-only by the kernel, whose erofs reads every image
        (the host's fsck.erofs, the Ubuntu LTS's, has no zstd), then
        unmounted and not kept.  As root (ci/unkernel-seed's,
        ci/compare.py's)."""
        img = at + ".erofs"
        self.blob("sha256:" + line["image"], img)
        os.mkdir(at)
        if subprocess.run(["mount", "-o", "ro,loop", "-t", "erofs", img, at]).returncode != 0:
            fatal(f"{self.what}: {line['package']}'s image did not mount")
        try:
            yield at
        finally:
            if subprocess.run(["umount", at]).returncode != 0:
                fatal(f"{self.what}: {at} did not unmount")
        os.rmdir(at)
        os.remove(img)

    def unpack(self, line, dest):
        """The files of the package of the fstab line line (mounted) copied
        into dest, which must not be there, as /sw/<package> holds them.
        The kernel and SDK a browser pins beside Unkernel's seed
        (fluffyci.pinned) are packages' files, read so."""
        with self.mounted(line, dest + ".mnt") as mnt:
            shutil.copytree(mnt, dest, symlinks=True)

    def digest(self, tag):
        """The image a tag names, the digest of its manifest's first layer
        (the image; a world's fstab), or None when the registry has no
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
        """oras ARGS as fluffy, the token on its stdin, its flags after the
        command's words (one, or two: oras manifest push); True when it
        worked.  A failed run is tried again twice, 15 s and then 60 s
        later: what oras does here (push, tag, manifest push) is addressed
        by content, so doing it again is safe, and a registry refuses a
        stream now and then (build 317's converge-perl: ghcr.io's HTTP/2
        REFUSED_STREAM mid-upload, which oras doesn't retry itself).  An
        outage still fails the step, after the third try.

        A run has a minute and a second for each MB of the files it
        pushes, then it is stopped and has failed: oras sets no limit of
        its own, and a connection can stall for long (build 384's binutils:
        573 s for a tree of 137 MiB, 4 s as a rule).  The third is let
        run."""
        n = 2 if args[:1] == ["manifest"] else 1
        files = [os.path.join(cwd or "", a.split(":")[0]) for a in args[n:]]
        limit = 60 + sum(os.path.getsize(f) for f in files if os.path.isfile(f)) // 1_000_000
        for wait in (15, 60, None):
            with open(self.token_file) as tok:
                try:
                    if subprocess.run(["oras", *args[:n], "--password-stdin", "-u", "fluffy", *args[n:]], stdin=tok,
                                      stdout=subprocess.DEVNULL, cwd=cwd, timeout=limit if wait else None).returncode == 0:
                        return True
                except subprocess.TimeoutExpired:
                    log(f"{self.what}: oras {' '.join(args[:n])} stopped after {limit} s")
            if wait is None:
                return False
            log(f"{self.what}: oras {' '.join(args[:n])} failed; trying again in {wait} s")
            time.sleep(wait)

    def github(self, path, method="GET"):
        """GitHub's API at path, with the token."""
        return request(GITHUB + path, {
            "Authorization": "Bearer " + self.token,
            "Accept": "application/vnd.github+json",
            "X-GitHub-Api-Version": "2022-11-28"}, method, what=self.what)
