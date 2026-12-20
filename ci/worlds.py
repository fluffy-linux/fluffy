#!/usr/bin/env python3
"""ci/worlds.py pin DIR | own DIR | fetch DIR | branch | tag KIND NAME PLATFORM: a native build's
two worlds, pinned once by its plan step, before any step runs, and the
same for every step after it (see NOTES, "Native builds and dependency
cycles": rule A, pinned at plan time); or, for a verify build
(FLUFFY_VERIFY=1), the commit's own world.

Every world pinned is this machine's architecture's (fluffyci.world.arch:
a phase of a build runs on its architecture's runners), its platform's
tags ending in .<arch> (a cross world's .<arch>.cross).

pin DIR: native-1, the native world the branch's tag (<branch>.<arch>)
names, by its own tag, commit-<commit>.<arch>, which never moves (the
same manifest, or fatal); and cross, this commit's cross world
(commit-<BUILDKITE_COMMIT>.<arch>.cross), published by this commit's
cross build; in the light lane's native round (FLUFFY_CI_LIGHT=1), its
light cross world instead (commit-<BUILDKITE_COMMIT>.<arch>.light,
published by its light cross build).  Each is fetched and verified (fluffyci.world.fetch: signed
by a trusted key, its header the tag's mode and commit, native-1's of the
branch), into DIR/native-1.fstab and DIR/cross.fstab, beside its
signature (.sig); and the record, a line "NAME TAG DIGEST" per world (its
manifest's digest), printed, which the plan step stores as the build's
meta-data worlds.  With no native world of the branch yet (bootstrap),
or one of another format than this checkout's (fluffyci.world.FORMAT_N:
an older one, which nothing reads), native-1 is left out.  native-1 is the machine's world (world's): a
package only another end state's plan has (unkernel-world's, built on
aarch64 too) is built in the build by rule A's (2), a cache hit when
nothing it mounts changed.

own DIR: a verify build's: this commit's own worlds, of the build's mode
(commit-<BUILDKITE_COMMIT>.<arch>, or with CROSS
commit-<BUILDKITE_COMMIT>.<arch>.cross), and natively those of every
platform built on this machine (aarch64's, unkernel's: one build's end
states), the ones being verified, their rows into DIR/own.fstab;
natively, also the two worlds its build was pinned to, as its header
names them (native-1, none at bootstrap, and cross), so that every
recipe checksum is that build's.  The record as pin prints it, with a
line "own TAG DIGEST" first for each.

fetch DIR: the worlds of the record (stdin), by their manifests'
digests, fetched and verified again into DIR, as pin or own leaves them.

branch: the build's branch (BUILDKITE_BRANCH), refused unless its name
is one CI builds (fluffyci.world.BRANCH, its tags' name): the plan
step's first check, before anything is built.

tag commit COMMIT PLATFORM [light] | tag branch BRANCH PLATFORM [light]:
the tag of the native world of PLATFORM (fluffyci.world.PLATFORMS) of the
commit COMMIT (commit-<commit>.<platform>, which never moves) or of the
branch BRANCH (<branch>.<platform>, its newest), or with light its light
world's (.light after it), printed: world.py names every
world's tag, for the scripts that ask one (ci/step's install test,
ci/unkernel-seed).

Environment: FLUFFY_CACHE_REGISTRY, read anonymously (the step runs
without sudo, and the token file is root's); BUILDKITE_BRANCH and
BUILDKITE_COMMIT (pin, own, branch); CROSS (own); FLUFFY_CI_LIGHT (pin).
"""
import os
import re
import sys

sys.dont_write_bytecode = True
sys.path.insert(0, os.path.dirname(os.path.realpath(__file__)))
from fluffyci import fatal, log  # noqa: E402
from fluffyci import fstab, registry, world  # noqa: E402

RECORD = re.compile(r"(own|native-1|cross) (?P<tag>" + world.TAG.pattern + r") (?P<digest>sha256:[0-9a-f]{64})")


def want(tag, platforms):
    """The header a world of tag must have: its commit and mode; tag must
    be a commit's world of one of platforms (its header doesn't say: its
    tag does)."""
    m = world.TAG.fullmatch(tag)
    if not m or not m.group("name").startswith("commit-") or m.group("platform") not in platforms:
        fatal(f"worlds: {tag} is not a commit's world of {' or '.join(platforms)}")
    mode = world.LIGHT[m.group("platform")][1] if m.group("light") else "cross" if m.group("cross") else "native"
    return {"commit": m.group("name").removeprefix("commit-"), "mode": mode}


def mine():
    """The platforms this machine's worlds are: its own, and natively the
    other end states built on it (unkernel, on aarch64)."""
    return [p for p, (_, m, _) in world.PLATFORMS.items() if m == world.arch()]


def pin(reg, d):
    commit, branch = os.environ.get("BUILDKITE_COMMIT", ""), os.environ.get("BUILDKITE_BRANCH", "")
    if not re.fullmatch(r"[0-9a-f]{40}", commit) or not branch:
        fatal("worlds: pin needs BUILDKITE_COMMIT (a SHA-1 commit) and BUILDKITE_BRANCH")
    out, a = [], world.arch()
    btag = world.branch_tag(branch, "native", a)
    status, _, _ = reg.get(f"manifests/{btag}", registry.MANIFEST_TYPES)
    f = os.path.join(d, "native-1.fstab")
    # (A world of another format, an older one's, signed or not: as none,
    # bootstrap's; no world of an older format is read.)
    if status == 200 and not world.get(reg, btag, f) and os.path.exists(f) and \
            world.format_of(f) not in (None, world.FORMAT_N):
        log(f"worlds: {btag} is a world of format {world.format_of(f)}, not {world.FORMAT_N}: no native-1, as at bootstrap")
        for x in (f, f + ".sig"):
            os.remove(x)
    elif status == 200:
        digest, head = world.fetch(reg, btag, f, {"mode": "native", "branch": branch})
        tag = world.commit_tag(head["commit"], "native", a)
        if reg.manifest(tag)[0] != digest:
            fatal(f"worlds: {btag} names a world that isn't {tag}'s")
        out.append(f"native-1 {tag} {digest}")
    elif status == 404:
        log(f"worlds: no native world of {branch} ({btag}): bootstrap, no native-1")
    else:
        fatal(f"worlds: GET manifest {btag}: HTTP {status}")
    tag = world.commit_tag(commit, "light" if os.environ.get("FLUFFY_CI_LIGHT") == "1" else "cross", a)
    digest, _ = world.fetch(reg, tag, os.path.join(d, "cross.fstab"), want(tag, [a]))
    out.append(f"cross {tag} {digest}")
    return out


def own(reg, d):
    commit = os.environ.get("BUILDKITE_COMMIT", "")
    if not re.fullmatch(r"[0-9a-f]{40}", commit):
        fatal("worlds: own needs BUILDKITE_COMMIT (a SHA-1 commit)")
    mode, a = "cross" if "CROSS" in os.environ else "native", world.arch()
    out, heads = [], []
    for p in mine() if mode == "native" else [a]:
        tag = world.commit_tag(commit, mode, p)
        f = os.path.join(d, f"own-{p}.fstab")
        digest, head = world.fetch(reg, tag, f, want(tag, mine()))
        out.append(f"own {tag} {digest}")
        heads.append(head)
    owns(d, out)
    if mode == "native":
        # (One build's end states: pinned alike.)
        head = heads[0]
        pins = [("native-1", head.get("native-1"), "native"), ("cross", head.get("cross"), "cross")]
        for name, c, m in pins:
            if any(h.get(name) != c for h in heads):
                fatal(f"worlds: {commit}'s worlds name other {name} worlds: {' '.join(h.get(name) or '-' for h in heads)}")
            if c == "seed":
                fatal(f"worlds: {commit}'s worlds were seeded (their native-1 their own build's seed, never published): "
                      "they can't be built again as they were")
            if c in (None, "-"):
                if name == "cross":
                    fatal(f"worlds: {commit}'s worlds' headers name no cross world")
                continue
            t = world.commit_tag(c, m, a)
            out.append(f"{name} {t} {world.fetch(reg, t, os.path.join(d, name + '.fstab'), want(t, [a]))[0]}")
    return out


def owns(d, record):
    """DIR/own.fstab: the rows of every own world of record (own-PLATFORM.fstab
    each), a package's once: one build's end states have the same row of
    each package they share."""
    rows = {}
    for line in record:
        p = RECORD.fullmatch(line).group("platform")
        for row in fstab.lines(os.path.join(d, f"own-{p}.fstab")):
            if rows.setdefault(row["package"], row) != row:
                fatal(f"worlds: two rows of {row['package']} in the commit's worlds")
    fstab.write(os.path.join(d, "own.fstab"), list(rows.values()))


def fetch(reg, d, record):
    out, owned = [], []
    for line in record.split("\n"):
        if not line:
            continue
        m = RECORD.fullmatch(line)
        if not m:
            fatal(f"worlds: not a pinned world: {line!r}")
        name, tag, digest = m.group(1), m.group("tag"), m.group("digest")
        f = os.path.join(d, (f"own-{m.group('platform')}" if name == "own" else name) + ".fstab")
        if world.fetch(reg, digest, f, want(tag, mine()))[0] != digest:
            fatal(f"worlds: {digest} is not the manifest fetched")
        out.append(name)
        if name == "own":
            owned.append(line)
    if owned:
        owns(d, owned)
    if "own" not in out and "cross" not in out:
        fatal("worlds: no cross world pinned")


def branch():
    b = os.environ.get("BUILDKITE_BRANCH", "")
    world.branch_tag(b, "native")
    log(f"worlds: {b}, a branch CI builds")

def tag(kind, name, platform, mode="native"):
    if platform not in world.PLATFORMS:
        fatal(f"worlds: no platform {platform} (only {' '.join(world.PLATFORMS)})")
    if kind == "commit":
        if not re.fullmatch(r"[0-9a-f]{40}", name):
            fatal(f"worlds: {name!r} is no commit (a SHA-1)")
        return world.commit_tag(name, mode, platform)
    return world.branch_tag(name, mode, platform)


def main(args):
    if args == ["branch"]:
        branch()
        return
    if args[:1] == ["tag"]:
        if len(args) not in (4, 5) or args[1] not in ("commit", "branch") or args[4:] not in ([], ["light"]):
            fatal(f"Usage: {sys.argv[0]} tag commit|branch <name> <platform> [light]")
        print(tag(*args[1:4], *args[4:]))
        return
    if len(args) != 2 or args[0] not in ("pin", "own", "fetch") or not os.path.isdir(args[1]):
        fatal(f"Usage: {sys.argv[0]} pin|own|fetch <directory> | branch | tag commit|branch <name> <platform> [light]")
    name = os.environ.get("FLUFFY_CACHE_REGISTRY")
    if not name:
        fatal("worlds: FLUFFY_CACHE_REGISTRY names no cache")
    reg = registry.Registry(name, None, what="worlds")
    if args[0] in ("pin", "own"):
        out = (pin if args[0] == "pin" else own)(reg, args[1])
        log("worlds: pinned " + ", ".join(out))
        print("\n".join(out))
    else:
        fetch(reg, args[1], sys.stdin.read())


if __name__ == "__main__":
    main(sys.argv[1:])
