#!/usr/bin/env python3
"""ci/cache.py build|check --rows DIR PKG: a CI build step's or check
step's dealings with the binary cache, around swctl, which builds and
checks and only ever reads the cache.

CI's tags (the user's design, 2026-11-28: a commit is all or nothing).  A
build step publishes its image as <pkg>.<recipe-checksum>.built, which
every later CI step, in any build, uses (the image is its recipe's output;
whether it is tested is another tag), and its deferred check's tree as
.tree; a check step whose tests pass tags the same image .checked, so a
later build doesn't run them again; and only the build's promote step
(ci/promote.py), after every check and the boot test passed, tags the
whole plan vetted, <pkg>.<recipe-checksum>: the only tag local builds, and
anyone else, ask for.  A tag, once there, never moves.

The step's rows (DIR/in, the lines of every package of PKG's plan but
PKG; see ci/step) become the root's fstab, whole: swctl then finds each
package by its line (one that is its recipe's), and fetches what PKG's
build mounts.  The fstab is replaced, not merged: what the step was
given is all it builds with, and a line an earlier step on the same
agent left would count only if it were its recipe's anyway; the images
stay, and one already here (its xattr checked) isn't downloaded again.

build: unless the cache has PKG's image already (vetted or .built: any
earlier CI build's, or a retried step's: its line is added to the
fstab), swctl builds it with CHECK deferred; its tree and image are
published.  DIR/out then has the rows given and the lines of PKG's whole
plan, PKG's own too.

check: once PKG's image is vetted or .checked, nothing.  Otherwise its
CHECK runs on the published tree (swctl check), against the images PKG was
built against, tested or not, and when it passes the image is tagged
.checked.  A retried check fetches the tree again; nothing is ever rebuilt.

Tags found are remembered for the agent's life in /sw/.build/cache-seen.bash
of the root (FLUFFY), one line cache_seen_digest[TAG]=DIGEST each: a vetted
or .built tag always names the same image, and every image fetched is
checked against its digest anyway.  The file is read only if it is root's
and no one else can write it (a planted .checked tag would skip a
package's tests), and a line that doesn't match is skipped.

Environment: FLUFFY, CROSS; FLUFFY_CACHE_REGISTRY and a readable
FLUFFY_CACHE_TOKEN_FILE.  Run as root.
"""
import os
import re
import stat
import subprocess
import sys

sys.dont_write_bytecode = True
sys.path.insert(0, os.path.dirname(os.path.realpath(__file__)))
from fluffyci import fatal, log, section  # noqa: E402
from fluffyci import plan, registry  # noqa: E402

REPO = os.path.dirname(os.path.dirname(os.path.realpath(__file__)))
ROOT = os.environ.get("FLUFFY", "")
TREE = f"{ROOT}/sw/.build/tree.squashfs"
FSTAB = f"{ROOT}/sw/.build/fstab"
SEEN = f"{ROOT}/sw/.build/cache-seen.bash"
LINE = re.compile(r"cache_seen_digest\[([A-Za-z0-9._-]+)\]=([0-9a-f]{64})")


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
                    f.write(f"cache_seen_digest[{tag}]={d}\n")
            except OSError:
                pass
        return d

    def push(self, path, tag, artifact_type):
        """path as the tag's single layer."""
        d, f = os.path.split(path)
        return registry.oras(["push", "--no-tty", "--artifact-type", artifact_type, f"{self.name}:{tag}",
                              f"{f}:application/vnd.fluffy.squashfs"], self.token_file, cwd=d)

    def tag(self, src, dst):
        """The version src names, tagged dst too, unless dst exists."""
        return bool(self.digest(dst)) or registry.oras(["tag", f"{self.name}:{src}", dst], self.token_file)


def swctl(*args):
    r = subprocess.run([os.path.join(REPO, "swctl"), *args], cwd=REPO)
    if r.returncode:
        sys.exit(r.returncode)


def target(rows, pkg):
    """Once the step's rows (DIR/in) are the root's fstab, PKG's plan as
    swctl status gives it, and PKG's entry of it (its version, CHECK,
    NEEDS, recipe checksum, image, state and line)."""
    plan.write_fstab(FSTAB, plan.rows(os.path.join(rows, "in")))
    status = plan.status([pkg])
    p = next(s for s in status if s["name"] == pkg)
    if not p["recipe"]:
        fatal(f"{pkg}: the rows don't name every image it builds with")
    return status, p


def write_out(rows, status, *more):
    """DIR/out: the rows the step was given and the lines of its whole
    plan (status: swctl status, which checks each is its recipe's), and
    MORE."""
    lines = set(plan.rows(os.path.join(rows, "in"))) | set(more)
    for s in status:
        if s["line"]:
            lines.add(s["line"])
        elif s["line"] is None and not any(m.startswith(f"/sw/{s['name']}-{s['version']}.squashfs ") for m in more):
            fatal(f"rows: {s['name']} has no line of its recipe")
    with open(os.path.join(rows, "out"), "w", encoding="utf-8") as f:
        f.write("".join(line + "\n" for line in sorted(lines, key=lambda l: l.encode())))


def tag(p, suffix=None):
    return f"{p['name'].replace('+', '_')}.{p['recipe']}" + (f".{suffix}" if suffix else "")


def build(cache, rows, status, p):
    vetted, built = tag(p), tag(p, "built")
    for t in (vetted, built):
        d = cache.digest(t)
        if d:
            line = plan.line(p, d, p["recipe"])
            plan.write_fstab(FSTAB, plan.rows(FSTAB) + [line])
            write_out(rows, status, line)
            log(f"CACHED({t})")
            return
    swctl("build", "--defer-check", p["name"])
    section("PUBLISH")
    if os.path.exists(TREE):
        tree = tag(p, "tree")
        if cache.digest(tree):
            log(f"{tree} is published already")
        elif cache.push(TREE, tree, "application/vnd.fluffy.tree.v1"):
            log(f"published {tree}")
        else:
            fatal(f"cache: could not publish {tree}")
        os.remove(TREE)
    image = f"{ROOT}/sw/{p['name']}-{p['version']}.squashfs"
    if not cache.digest(built) and not cache.push(image, built, "application/vnd.fluffy.image.v1"):
        fatal(f"cache: could not publish {built}")
    log(f"published {built}")
    write_out(rows, plan.status([p["name"]]))


def check(cache, rows, status, p):
    if not p["line"]:
        fatal(f"check {p['name']}: the rows have no line of its recipe (build-{p['name']}'s rows do)")
    vetted, built, checked, tree = tag(p), tag(p, "built"), tag(p, "checked"), tag(p, "tree")
    if cache.digest(vetted):
        log(f"VETTED({vetted})")
        return
    if not cache.digest(built):
        fatal(f"check {p['name']}: this build has no image of {vetted} (build-{p['name']} publishes it)")
    if cache.digest(checked):
        log(f"CHECKED({checked}, earlier)")
        return
    if p["check"]:
        d = cache.digest(tree)
        if not d:
            fatal(f"check {p['name']}: the cache has no {tree}")
        cache.reg.blob("sha256:" + d, TREE)
        swctl("check", p["name"])
    section("PUBLISH")
    if not cache.tag(built, checked):
        fatal(f"cache: could not tag {checked}")
    log(f"CHECKED({checked})")


def main(args):
    if len(args) != 4 or args[0] not in ("build", "check") or args[1] != "--rows":
        fatal(f"Usage: {sys.argv[0]} build|check --rows DIR <package>")
    kind, rows, pkg = args[0], args[2], args[3].rsplit("/", 1)[-1]
    name, token_file = os.environ.get("FLUFFY_CACHE_REGISTRY"), os.environ.get("FLUFFY_CACHE_TOKEN_FILE")
    if not name or not token_file or not os.access(token_file, os.R_OK):
        fatal(f"{kind} is for CI steps: it needs FLUFFY_CACHE_REGISTRY and a readable FLUFFY_CACHE_TOKEN_FILE")
    section("PREPARE")
    cache = Cache(name, token_file)
    (build if kind == "build" else check)(cache, rows, *target(rows, pkg))


if __name__ == "__main__":
    main(sys.argv[1:])
