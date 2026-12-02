#!/usr/bin/env python3
"""ci/cache.py build|check --rows DIR RECIPE: a CI build step's or check
step's dealings with the binary cache for PKG, the package of RECIPE (a
recipe file's path, as swbuild takes it), around swbuild, which builds and
checks and only ever reads the cache.

The cache's tags are named by recipe checksums alone (the user,
2026-12-01).  CI's own (the user's design, 2026-11-28: a commit is all or
nothing): a build step publishes its image as <recipe>.built, which every
later CI step, in any build, uses (the image is its recipe's output;
whether it is tested is another tag), and its deferred check's tree as
<recipe>.tree; a check step whose tests pass tags the same image
<recipe>.checked, so a later build doesn't run them again.  Only the
build's promote step (ci/promote.py), after every check and the boot test
passed, tags the whole plan vetted, <recipe>: the only tag local builds,
and anyone else, ask for.  A tag, once there, never moves: right before a
push or a tag, ci/ looks the tag up, and pushes nothing when it is there
as the same image, and stops when it is there as another
(registry.there); but a .tree there already is kept whatever it holds,
since a tree isn't reproducible.

The step's rows (DIR/in, the lines of every package of PKG's plan but
PKG; see ci/step) become the root's fstab, whole: swbuild then finds each
package by its line (one that is its recipe's), and fetches what PKG's
build mounts.  The fstab is replaced, not merged: what the step was
given is all it builds with, and a line an earlier step on the same
agent left would count only if it were its recipe's anyway; the images
stay, and one already here (its xattr checked) isn't downloaded again.
PKG's own line is the one naming its image's file, as swbuild plan gives
it, read through libmount (fluffyci.fstab): swbuild writes every line.

build: swbuild build --defer-check, told to take a .built image too
(FLUFFY_CACHE_SUFFIXES): when the cache has PKG's image, vetted or .built
(any earlier CI build's, or a retried step's), swbuild writes its line
without fetching it; otherwise it builds it with CHECK deferred, and the
tree and image are published.  DIR/out is then the root's fstab: the rows
given and PKG's line.

check: once PKG's image is vetted or .checked, nothing.  Otherwise its
CHECK runs on the published tree (swbuild check), against the images PKG was
built against, tested or not, and when it passes the image is tagged
.checked.  A retried check fetches the tree again; nothing is ever rebuilt.

Tags found are remembered for the agent's life in /sw/.build/cache-seen of
the root (FLUFFY), one line "TAG DIGEST" each: a vetted or .built tag
always names the same image, and every image fetched is checked against
its digest anyway.  The file is read only if it is root's
and no one else can write it (a planted .checked tag would skip a
package's tests), and a line that doesn't match is skipped.

Environment: FLUFFY, CROSS; FLUFFY_CACHE_REGISTRY and a readable
FLUFFY_CACHE_TOKEN_FILE.  Run as root.
"""
import os
import re
import stat
import sys

sys.dont_write_bytecode = True
sys.path.insert(0, os.path.dirname(os.path.realpath(__file__)))
from fluffyci import fatal, log, section  # noqa: E402
from fluffyci import fstab, plan, registry  # noqa: E402

ROOT = os.environ.get("FLUFFY", "")
TREE = f"{ROOT}/sw/.build/tree.squashfs"
FSTAB = f"{ROOT}/sw/.build/fstab"
SEEN = f"{ROOT}/sw/.build/cache-seen"
LINE = re.compile(r"([A-Za-z0-9._-]+) ([0-9a-f]{64})")


class Cache:
    def __init__(self, name, token_file):
        self.name, self.token_file = name, token_file
        self.reg = registry.Registry(name, registry.read_token(token_file), what="cache")
        self.seen = {}
        try:
            st = os.stat(SEEN)
            if stat.S_ISREG(st.st_mode) and st.st_uid == 0 and stat.S_IMODE(st.st_mode) == 0o644:
                with open(SEEN) as f:
                    for line in f.read().split("\n"):
                        m = LINE.fullmatch(line)
                        if m:
                            self.seen[m.group(1)] = m.group(2)
        except FileNotFoundError:
            pass

    def digest(self, tag):
        """The image tag names, or None; remembered once found."""
        if tag in self.seen:
            return self.seen[tag]
        d = registry.image_digest(self.reg, tag)
        if d and re.fullmatch(r"[A-Za-z0-9._-]+", tag):
            self.seen[tag] = d
            try:
                if not os.path.exists(SEEN):
                    fd = os.open(SEEN, os.O_WRONLY | os.O_CREAT | os.O_EXCL, 0o644)
                    os.fchmod(fd, 0o644)
                    os.close(fd)
                with open(SEEN, "a") as f:
                    f.write(f"{tag} {d}\n")
            except OSError:
                pass
        return d

    def push(self, path, tag, artifact_type, sha256):
        """path, whose sha256 is sha256, as the tag's single layer, unless
        the tag is there already (registry.there: as that image, or fatal;
        with sha256 None, as any, which is kept)."""
        if registry.there(self.digest, tag, sha256):
            log(f"{tag} is there already" + ("" if sha256 else ": kept as it is"))
            return
        d, f = os.path.split(path)
        if not registry.oras(["push", "--no-tty", "--artifact-type", artifact_type, f"{self.name}:{tag}",
                              f"{f}:application/vnd.fluffy.squashfs"], self.token_file, cwd=d):
            fatal(f"cache: could not publish {tag}")
        log(f"published {tag}")

    def tag(self, src, dst, sha256):
        """The version src names, the image sha256, tagged dst too, unless
        dst is there already (registry.there: as that image, or fatal)."""
        if registry.there(self.digest, dst, sha256):
            log(f"{dst} is there already")
            return True
        return registry.oras(["tag", f"{self.name}:{src}", dst], self.token_file)


def target(rows, recipe):
    """RECIPE's package as swbuild plan gives it (its name, file, ...),
    once the step's rows (DIR/in) are the root's fstab."""
    p = next(p for p in plan.load([recipe])["packages"] if p["name"] == os.path.basename(recipe))
    plan.write_fstab(FSTAB, plan.rows(os.path.join(rows, "in")))
    return p


def line(p):
    """p's line in the root's fstab: the one naming its image's file."""
    for l in fstab.lines(FSTAB):
        if l["source"] == p["file"] and l["recipe"] and l["image"]:
            return l
    fatal(f"{p['name']}: the fstab has no line of {p['file']}")


def found(cache, l, tag):
    """Whether the cache has tag, which must then be l's image."""
    d = cache.digest(tag)
    if d and d != l["image"]:
        fatal(f"cache: {tag} is not the image of the line {l['line']}")
    return bool(d)


def build(cache, rows, recipe):
    p = target(rows, recipe)
    # Only a tree this step's build leaves is published.
    if os.path.exists(TREE):
        os.remove(TREE)
    plan.run("build", "--defer-check", recipe, env={"FLUFFY_CACHE_SUFFIXES": ".built"})
    l = line(p)
    vetted, built, tree = (l["recipe"] + s for s in ("", ".built", ".tree"))
    cached = next((t for t in (vetted, built) if found(cache, l, t)), None)
    if cached:
        log(f"CACHED({cached})")
    else:
        section("PUBLISH")
        # A tree isn't reproducible (it keeps its files' times), and one
        # there already is of a build of the same recipe, whose image is:
        # it is kept, whatever its digest (a retried step's, say).
        if os.path.exists(TREE):
            cache.push(TREE, tree, "application/vnd.fluffy.tree.v1", None)
        cache.push(ROOT + p["file"], built, "application/vnd.fluffy.image.v1", l["image"])
    if os.path.exists(TREE):
        os.remove(TREE)
    with open(os.path.join(rows, "out"), "w", encoding="utf-8") as f:
        f.write("".join(r + "\n" for r in sorted({l["line"] for l in fstab.lines(FSTAB)}, key=str.encode)))


def check(cache, rows, recipe):
    p = target(rows, recipe)
    l = line(p)
    vetted, built, checked, tree = (l["recipe"] + s for s in ("", ".built", ".checked", ".tree"))
    if found(cache, l, vetted):
        log(f"VETTED({vetted})")
        return
    if found(cache, l, checked):
        log(f"CHECKED({checked}, earlier)")
        return
    if not found(cache, l, built):
        fatal(f"check {p['name']}: the cache has no {built} (build-{p['name']} publishes it)")
    d = cache.digest(tree)
    if not d:
        fatal(f"check {p['name']}: the cache has no {tree}")
    cache.reg.blob("sha256:" + d, TREE)
    plan.run("check", recipe)
    section("PUBLISH")
    if not cache.tag(built, checked, l["image"]):
        fatal(f"cache: could not tag {checked}")
    log(f"CHECKED({checked})")


def main(args):
    if len(args) != 4 or args[0] not in ("build", "check") or args[1] != "--rows":
        fatal(f"Usage: {sys.argv[0]} build|check --rows DIR <recipe>")
    kind, rows, recipe = args[0], args[2], args[3]
    name, token_file = os.environ.get("FLUFFY_CACHE_REGISTRY"), os.environ.get("FLUFFY_CACHE_TOKEN_FILE")
    if not name or not token_file or not os.access(token_file, os.R_OK):
        fatal(f"{kind} is for CI steps: it needs FLUFFY_CACHE_REGISTRY and a readable FLUFFY_CACHE_TOKEN_FILE")
    section("PREPARE")
    cache = Cache(name, token_file)
    (build if kind == "build" else check)(cache, rows, recipe)


if __name__ == "__main__":
    main(sys.argv[1:])
