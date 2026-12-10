"""World manifests: the signed fstab of a promoted plan (see ci/promote.py),
written (write), read (verify), fetched from the registry and verified
(get, fetch), and their tags (commit_tag, branch_tag, TAG), each an
architecture's (PLATFORMS, arch).  A manifest
is read and written through libmount (fluffyci.fstab), its header as the
intro comment; only signify reads its bytes, to check the signature.
Trusted keys are /etc/sw/<source>.fstab.pub, or on a system with none (a
CI agent) the checkout's etc/sw/*.fstab.pub."""
import glob
import os
import re
import shutil
import subprocess

from . import REPO, fatal, fstab

# The format: its first line, then "# KEY VALUE" lines of these keys, in
# this order, then the rows; a native world's header goes on with
# NATIVE_KEYS: the worlds its build was pinned to (native-1's commit, -
# at bootstrap, or seed when its build seeded itself; cross's), and the mount points its builds took from each
# (comma-separated, - for none), its own builds' included.
FORMAT = "# fluffy-world 2"
KEYS = ("commit", "created", "branch", "mode", "targets")
NATIVE_KEYS = ("native-1", "cross", "from-native-1", "from-here", "from-cross")
# The architectures a world is built for, as swbuild names them (bash's
# HOSTTYPE, which its recipe checksums carry: X-Fluffy-Arch), each with
# its OCI platform's architecture (the joined world's index: commit_tag).
PLATFORMS = {"x86_64": "amd64", "aarch64": "arm64"}
# A world's tag, as commit_tag and branch_tag make it: an architecture's
# world (group 3, its architecture), or with none the index joining a
# commit's native worlds, one an architecture.
TAG = re.compile(r"world\.([0-9a-f]{40}|branch-[0-9a-f]+)(\.cross)?(?:\.(" + "|".join(PLATFORMS) + r"))?")


def write(path, rows, commit, created, branch, mode, targets, native=None):
    """The world manifest of rows (fstab lines, as fluffyci.fstab reads
    them), the plan of targets built at commit, of that date, on branch,
    in mode, written to path; native, a native world's NATIVE_KEYS'
    values."""
    head = dict(zip(KEYS, (commit, created, branch, mode, " ".join(targets))))
    more = [f"# {k} {native[k]}\n" for k in NATIVE_KEYS] if native else []
    fstab.write(path, rows, "".join([FORMAT + "\n", *(f"# {k} {head[k]}\n" for k in KEYS), *more]))


def arch():
    """This machine's architecture, as swbuild's HOSTTYPE names it (Linux's
    uname -m): the one whose worlds a CI step here builds, pins and
    promotes."""
    a = os.uname().machine
    if a not in PLATFORMS:
        fatal(f"world: no world is built for {a} (only {' '.join(PLATFORMS)})")
    return a


def commit_tag(commit, mode, arch=None):
    """A commit's world's tag: world.<commit>, with .cross for a cross
    world, and .<arch> for arch's (each built on its own runners, its
    recipe checksums its own); without arch, the index of the commit's
    native worlds, joined once every architecture's is promoted
    (ci/promote.py --join), which a system's swctl reads its own
    architecture's from."""
    return "world." + commit + (".cross" if mode == "cross" else "") + ("." + arch if arch else "")


def branch_tag(branch, mode, arch=None):
    """The branch's moving tag: world.branch-<hex of its UTF-8 bytes> (OCI
    tags can't hold every branch name), as commit_tag goes on."""
    return commit_tag("branch-" + branch.encode().hex(), mode, arch)


def signify():
    for c in ("signify-openbsd", "signify"):
        if shutil.which(c):
            return c
    fatal("world: no signify (Debian and Ubuntu: apt-get install signify-openbsd)")


def keys():
    k = sorted(glob.glob("/etc/sw/*.fstab.pub")) or sorted(glob.glob(os.path.join(REPO, "etc/sw/*.fstab.pub")))
    if not k:
        fatal("world: no trusted keys (/etc/sw/*.fstab.pub)")
    return k


def verify(path, sig):
    """The header of the world manifest path ({"commit", "created",
    "mode", "branch", "targets"}, and a native world's NATIVE_KEYS), if sig
    is a good signature of it by a trusted key and it is a world manifest
    of this format (FORMAT); else None."""
    s = signify()
    if not any(subprocess.run([s, "-V", "-q", "-p", k, "-m", path, "-x", sig],
                              stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL).returncode == 0 for k in keys()):
        return None
    # The header, the intro comment: its "#" lines before the rows, up to
    # a blank line.
    lines = fstab.read(path)[0].split("\n")
    if lines[0] != FORMAT:
        return None
    head = {}
    for line in lines[1:]:
        if not line.startswith("#"):
            break
        m = re.fullmatch(r"# (" + "|".join(KEYS + NATIVE_KEYS) + r") (.*)", line)
        if m:
            head[m.group(1)] = m.group(2)
    if not (re.fullmatch(r"[0-9a-f]{40}", head.get("commit", "")) and head.get("mode") in ("cross", "native")
            and re.fullmatch(r"\d{4}-\d\d-\d\dT\d\d:\d\d:\d\dZ", head.get("created", ""))
            and head.get("branch")):
        return None
    return head


def get(reg, ref, path, manifest=None):
    """The world manifest ref (a tag, or its manifest's digest; manifest,
    its manifest read already) names, fetched from the registry reg into
    path, its signature into path.sig, and verified (verify): (its
    manifest's digest, its header); None if it is no world manifest
    signed by a trusted key."""
    digest, m = (ref, manifest) if manifest else reg.manifest(ref)
    layer = {l.get("mediaType"): l.get("digest", "") for l in m.get("layers") or []}
    rows, sig = layer.get("application/vnd.fluffy.fstab"), layer.get("application/vnd.fluffy.signify")
    if m.get("artifactType") != "application/vnd.fluffy.world.v1" or not rows or not sig:
        return None
    reg.blob(rows, path)
    reg.blob(sig, path + ".sig")
    head = verify(path, path + ".sig")
    return (digest, head) if head else None


def fetch(reg, ref, path, want):
    """The world manifest ref names, as get gives it, its header's values
    those of want ({key: value}).  Fatal on anything else: a world is used
    only when signed."""
    got = get(reg, ref, path)
    if not got:
        fatal(f"world: {ref} is not a world manifest signed by a trusted key")
    digest, head = got
    for k, v in want.items():
        if head.get(k) != v:
            fatal(f"world: {ref}'s {k} is {head.get(k)}, not {v}")
    return digest, head
