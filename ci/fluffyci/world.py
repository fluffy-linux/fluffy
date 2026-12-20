"""World manifests: the signed fstab of a promoted plan (see ci/promote.py),
written (write), read (verify), fetched from the registry and verified
(get, fetch), and their tags (commit_tag, branch_tag, TAG), each a
platform's (PLATFORMS, platform), built on a machine (ARCHES, arch).  A
manifest is read and written through libmount (fluffyci.fstab), its header
as the intro comment; only signify reads its bytes, to check the
signature.  Trusted keys are /etc/sw/<source>.fstab.pub, or on a system
with none (a CI agent) the checkout's etc/sw/*.fstab.pub."""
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
FORMAT_N = 3  # erofs images since 2026-12-17 (2: SquashFS); libfluffy's FL_WORLD_FORMAT reads it
FORMAT = f"# fluffy-world {FORMAT_N}"
KEYS = ("commit", "created", "branch", "mode", "targets")
NATIVE_KEYS = ("native-1", "cross", "from-native-1", "from-here", "from-cross")
# The machines CI builds on, as swbuild names them (bash's HOSTTYPE,
# which its recipe checksums carry: X-Fluffy-Arch), each its own runners.
ARCHES = ("x86_64", "aarch64")
# The platforms a world is published for, each: its world recipe, the
# machine it is built on, and its OCI platform, its entry in the index
# that joins a commit's native worlds (ci/promote.py --join), which a
# system's swctl picks its own from (common.sh's reg_manifest).  A
# machine's world, machine-world (world, all of Fluffy's software, and a
# machine's own: named world until 2026-12-17), its machine's; Unkernel's,
# unkernel-world,
# built on aarch64 (its guest's user mode is arm64: Unkernel's kernel
# reports aarch64), an entry of arm64's with the variant unkernel, which
# swctl takes on Unkernel's kernel alone (the user, 2026-12-15: "Kernel
# deciding sounds nice").  (OCI's variant is a CPU's, v8 for arm64; an
# unknown one keeps generic clients, containerd's matcher, off the entry
# for plain linux/arm64, which os.features, closer in meaning, wouldn't:
# they ignore it on Linux.)
PLATFORMS = {
    "x86_64": ("machine-world", "x86_64", {"architecture": "amd64", "os": "linux"}),
    "aarch64": ("machine-world", "aarch64", {"architecture": "arm64", "os": "linux"}),
    "unkernel": ("unkernel-world", "aarch64", {"architecture": "arm64", "os": "linux", "variant": "unkernel"}),
}
# The light lane's world recipe of each platform (NOTES, "Light: a small
# browser world first, the full world behind it"): the light world it
# publishes before the full one, a machine's built cross alone, Unkernel's
# by the lane's native round (the user, 2026-12-20: "A"), none of it
# checked; each published under the light tags (the tag mode light:
# commit-<commit>.<platform>.light, <branch>.<platform>.light, and the
# index joining them, commit-<commit>.light and <branch>.light), never
# under a full world's.  Each with the mode its header has: a machine's
# light world is its light cross build's world, which the lane's native
# round pins as its cross world too; Unkernel's is native.
LIGHT = {"x86_64": ("light-world", "cross"), "aarch64": ("light-world", "cross"),
         "unkernel": ("unkernel-light-world", "native")}
# The world recipes, each an end state of its machine's native build or
# of the light lane.
RECIPES = tuple(dict.fromkeys([r for r, _, _ in PLATFORMS.values()] + [r for r, _ in LIGHT.values()]))
# The worlds a commit's build publishes, (tag mode, platform) each: a
# cross world of each machine's own world (a cross build plans
# machine-world alone: .buildkite/pipeline.yml), every platform's native
# world, and every platform's light world.
WORLDS = tuple([("cross", p) for p, (r, _, _) in PLATFORMS.items() if r == "machine-world"] +
               [("native", p) for p in PLATFORMS] + [("light", p) for p in LIGHT])
# A branch CI builds (the user, 2026-12-15: "we need to keep our release
# branches [a-z][a-z0-9]*", "I'm ok capping at 32"): its name is its
# tags' (branch_tag), as OCI tags allow it ([A-Za-z0-9_][A-Za-z0-9._-]
# {0,127}) and apart from the cache's (64 hex digits, a recipe
# checksum's, and a commit's, commit-<id>).
BRANCH = re.compile(r"[a-z][a-z0-9]{0,31}")
# A world's tag, as commit_tag and branch_tag make it: a platform's world
# (its platform the group platform, a cross world's with .cross after it,
# a light world's with .light), or with none the index joining a commit's
# or a branch's native worlds (group name: commit-<id>, or the branch), or
# its light worlds (.light after it).
TAG = re.compile(r"(?P<name>commit-[0-9a-f]{40}|" + BRANCH.pattern + r")"
                 r"(?:\.(?P<platform>" + "|".join(PLATFORMS) + r")(?P<cross>\.cross(?!\.light))?)?(?P<light>\.light)?")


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
    if a not in ARCHES:
        fatal(f"world: no world is built for {a} (only {' '.join(ARCHES)})")
    return a


def platform(recipe):
    """The platform whose world the world recipe recipe's plan is, built
    on this machine: world, this machine's; unkernel-world, unkernel,
    on aarch64 alone; a light world recipe likewise (LIGHT)."""
    a = arch()
    for p, (r, m, _) in PLATFORMS.items():
        if (r == recipe or LIGHT[p][0] == recipe) and m == a:
            return p
    fatal(f"world: {recipe} is no world built on {a} ({', '.join(f'{r} on {m}' for r, m, _ in PLATFORMS.values())}, "
          f"and their light worlds)")


def light(recipe):
    """Whether the world recipe recipe is a light world's (LIGHT)."""
    return recipe in (r for r, _ in LIGHT.values())


def commit_tag(commit, mode, platform=None):
    """A commit's world's tag: commit-<commit>, then .<platform> for a
    platform's (each its own recipe checksums: its machine's), and .cross
    after it for a cross world, .light for a light one (the tag mode
    light, whatever its header's mode); without a platform, the index of
    the commit's native worlds (or, .light, of its light worlds), joined
    once every platform's is promoted (ci/promote.py --join), which a
    system's swctl reads its own platform's from.  The prefix keeps a commit's tags apart from the
    cache's, bare 64-digit recipe checksums, whether git's ids are SHA-1's
    or SHA-256's."""
    return tag("commit-" + commit, mode, platform)


def branch_tag(branch, mode, platform=None):
    """The branch's moving tag, its name (BRANCH: fatal on any other)
    as commit_tag goes on."""
    if not BRANCH.fullmatch(branch):
        fatal(f"world: {branch!r} is no branch CI builds: its name must be {BRANCH.pattern} (its tags')")
    return tag(branch, mode, platform)


def tag(name, mode, platform):
    if not platform and mode == "cross":
        fatal("world: an index joins native or light worlds alone")
    return name + ("." + platform if platform else "") + {"cross": ".cross", "light": ".light"}.get(mode, "")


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


def format_of(path):
    """The format of the world manifest at path, its first line's N
    ("# fluffy-world N"); None if it has none."""
    m = re.fullmatch(r"# fluffy-world ([1-9][0-9]*)", fstab.read(path)[0].split("\n")[0])
    return int(m.group(1)) if m else None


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
