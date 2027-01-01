#!/usr/bin/env python3
"""ci/worlds.py pin DIR | own DIR | fetch DIR | branch | tag KIND NAME PLATFORM | tools FSTAB OUT | world TAG OUT:
a native build's two worlds, pinned once by its plan step, before any step
runs, and the same for every step after it (see NOTES, "Native builds and
dependency cycles": rule A, pinned at plan time); or, for a verify build
(FLUFFY_VERIFY=1), those the commit's own worlds were built with.

Every world pinned is this machine's architecture's (fluffyci.world.arch:
a phase of a build runs on its architecture's runners), its platform's
tags ending in .<arch> (a cross world's .<arch>.cross).

pin DIR: native-1, the native world the branch's tag (<branch>.<arch>)
names, by its own tag, commit-<commit>.<arch>, which never moves (the
same manifest, or fatal); and cross, this commit's cross world
(commit-<BUILDKITE_COMMIT>.<arch>.cross), published by this commit's
cross build.  The light lane's native build pins the same two as the full
one behind it, so that what both build is built once.  Each is fetched
and verified (fluffyci.world.fetch: signed by a trusted key, its header
the tag's mode and commit), into
DIR/native-1.fstab and DIR/cross.fstab, beside its signature (.sig); and
the record, a line "NAME TAG DIGEST" per world (its manifest's digest),
printed, which the plan step stores as the build's meta-data worlds.
With no native world of the branch yet (bootstrap), or one of another
format than this checkout's (fluffyci.world.FORMAT_N: an older one, which
nothing reads), native-1 is left out; of another branch than main, main's
is taken then, so that a branch begins where main is.  And what is merged
into a branch brings its world along: a commit of this one's history,
newer than the one the branch's tag is at, whose build went through to
the join (its index, commit-<commit>, is there), has native-1.  From the
branch's own old world, all that the merged branch built would be built
once more.

For a platform that no machine runs (FLUFFY_CI_FOR: fluffyci.world.FOR),
one world alone: tools, the world of this machine that builds it, this
commit's own, promoted by now (commit-<commit>.<arch>; in the light lane
its light one), or that of the commit FLUFFY_CI_TOOLS (a phase tried
alone).

own DIR: a verify build's: the two worlds this commit's native build was
pinned to, as the header of its own names them (commit-<commit>.<arch>'s):
native-1 and cross, so that every recipe checksum is that build's: a
seeded build's, whose native-1 nobody can fetch, are refused.  The record
as pin prints it.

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

tools FSTAB OUT: FSTAB a world of a platform that no machine runs (its
header read, its signature checked by whoever fetched it): the world whose
tools built it, which has what runs it too (Unkernel's kernel and SDK,
node), fetched and verified into OUT; its tag printed.

world TAG OUT: the native or light world TAG, a commit's (tag's), fetched
and verified into OUT (ci/step needs-check).

Environment: FLUFFY_CACHE_REGISTRY, read anonymously (the step runs
without sudo, and the token file is root's); BUILDKITE_BRANCH and
BUILDKITE_COMMIT (pin, own, branch).
"""
import concurrent.futures
import os
import re
import subprocess
import sys

sys.dont_write_bytecode = True
sys.path.insert(0, os.path.dirname(os.path.realpath(__file__)))
import fluffyci  # noqa: E402
from fluffyci import fatal, log  # noqa: E402
from fluffyci import registry, world  # noqa: E402

RECORD = re.compile(r"(native-1|cross|tools) (?P<tag>" + world.TAG.pattern + r") (?P<digest>sha256:[0-9a-f]{64})")


def want(tag, platforms):
    """The header a world of tag must have: its commit and mode; tag must
    be a commit's world of one of platforms (its header doesn't say: its
    tag does)."""
    m = world.TAG.fullmatch(tag)
    if not m or not m.group("name").startswith("commit-") or m.group("platform") not in platforms:
        fatal(f"worlds: {tag} is not a commit's world of {' or '.join(platforms)}")
    return {"commit": m.group("name").removeprefix("commit-"), "mode": "cross" if m.group("cross") else "native"}


def joined_since(reg, old, new):
    """The newest commit after old, up to new, whose worlds a build has
    joined (its index is there); None when there is none, or when this
    checkout doesn't have old (history rewritten)."""
    p = subprocess.run(["git", "-c", f"safe.directory={fluffyci.REPO}", "rev-list", f"{old}..{new}"],
                       cwd=fluffyci.REPO, stdout=subprocess.PIPE, stderr=subprocess.DEVNULL, text=True)
    commits = p.stdout.split()
    index = [world.commit_tag(c, "native") for c in commits]
    with concurrent.futures.ThreadPoolExecutor(16) as pool:
        for c, i, (status, _, _) in zip(commits, index, pool.map(
                lambda i: reg.get(f"manifests/{i}", registry.MANIFEST_TYPES), index)):
            if status == 200:
                return c
            if status != 404:
                fatal(f"worlds: GET manifest {i}: HTTP {status}")
    return None


def pin(reg, d):
    commit, branch = os.environ.get("BUILDKITE_COMMIT", ""), os.environ.get("BUILDKITE_BRANCH", "")
    if not re.fullmatch(r"[0-9a-f]{40}", commit) or not branch:
        fatal("worlds: pin needs BUILDKITE_COMMIT (a SHA-1 commit) and BUILDKITE_BRANCH")
    out, a = [], world.arch()
    if world.built_for():
        tag = world.commit_tag(os.environ.get("FLUFFY_CI_TOOLS") or commit,
                               "light" if os.environ.get("FLUFFY_CI_LIGHT") == "1" else "native", a)
        digest, _ = world.fetch(reg, tag, os.path.join(d, "tools.fstab"), want(tag, [a]))
        return [f"tools {tag} {digest}"]
    btag = world.branch_tag(branch, "native", a)
    status, _, _ = reg.get(f"manifests/{btag}", registry.MANIFEST_TYPES)
    if status == 404 and branch != "main":
        # A branch begins from main's world, or it would build everything
        # once more from the cross world.
        log(f"worlds: no native world of {branch} ({btag}) yet: main's")
        branch = "main"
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
        digest, head = world.fetch(reg, btag, f, {"mode": "native"})
        merged = joined_since(reg, head["commit"], commit)
        if merged:
            btag = world.commit_tag(merged, "native", a)
            log(f"worlds: {merged[:12]}'s worlds were merged, newer than {head['commit'][:12]}'s: native-1 is {btag}")
            digest, head = world.fetch(reg, btag, f, want(btag, [a]))
        tag = world.commit_tag(head["commit"], "native", a)
        if reg.manifest(tag)[0] != digest:
            fatal(f"worlds: {btag} names a world that isn't {tag}'s")
        out.append(f"native-1 {tag} {digest}")
    elif status == 404:
        log(f"worlds: no native world of {branch} ({btag}): bootstrap, no native-1")
    else:
        fatal(f"worlds: GET manifest {btag}: HTTP {status}")
    tag = world.commit_tag(commit, "cross", a)
    digest, _ = world.fetch(reg, tag, os.path.join(d, "cross.fstab"), want(tag, [a]))
    out.append(f"cross {tag} {digest}")
    return out


def own(reg, d):
    commit = os.environ.get("BUILDKITE_COMMIT", "")
    if not re.fullmatch(r"[0-9a-f]{40}", commit):
        fatal("worlds: own needs BUILDKITE_COMMIT (a SHA-1 commit)")
    a, out = world.arch(), []
    tag = world.commit_tag(commit, "native", a)
    head = world.fetch(reg, tag, os.path.join(d, "own.fstab"), want(tag, [a]))[1]
    for name, mode in (("native-1", "native"), ("cross", "cross")):
        c = head.get(name)
        if c == "seed":
            fatal(f"worlds: {commit}'s world was seeded (its native-1 its own build's seed, never published): "
                  "it can't be built again as it was")
        if c in (None, "-"):
            fatal(f"worlds: {commit}'s world's header names no {name} world")
        t = world.commit_tag(c, mode, a)
        out.append(f"{name} {t} {world.fetch(reg, t, os.path.join(d, name + '.fstab'), want(t, [a]))[0]}")
    return out


def fetch(reg, d, record):
    out = []
    for line in record.split("\n"):
        if not line:
            continue
        m = RECORD.fullmatch(line)
        if not m:
            fatal(f"worlds: not a pinned world: {line!r}")
        name, tag, digest = m.group(1), m.group("tag"), m.group("digest")
        if world.fetch(reg, digest, os.path.join(d, name + ".fstab"), want(tag, [world.arch()]))[0] != digest:
            fatal(f"worlds: {digest} is not the manifest fetched")
        out.append(name)
    if ("tools" if world.built_for() else "cross") not in out:
        fatal("worlds: no cross world pinned, or no tools'")


def tools(reg, path, out):
    head = world.header(path)
    if not head or not re.fullmatch(r"[0-9a-f]{40}", head.get("tools", "")):
        fatal(f"worlds: {path}'s header names no world whose tools built it")
    light = any(world.light(t) for t in head["targets"].split())
    p = next(p for p, (_, m, _) in world.PLATFORMS.items() if m == world.arch() and p not in world.FOR)
    t = world.commit_tag(head["tools"], "light" if light else "native", p)
    world.fetch(reg, t, out, want(t, [p]))
    return t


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
    if not (len(args) == 3 and args[0] in ("tools", "world") or
            len(args) == 2 and args[0] in ("pin", "own", "fetch") and os.path.isdir(args[1])):
        fatal(f"Usage: {sys.argv[0]} pin|own|fetch <directory> | branch | tag commit|branch <name> <platform> [light]"
              " | tools <fstab> <out> | world <tag> <out>")
    name = os.environ.get("FLUFFY_CACHE_REGISTRY")
    if not name:
        fatal("worlds: FLUFFY_CACHE_REGISTRY names no cache")
    reg = registry.Registry(name, None, what="worlds")
    if args[0] == "tools":
        print(tools(reg, *args[1:]))
    elif args[0] == "world":
        world.fetch(reg, args[1], args[2], want(args[1], world.PLATFORMS))
    elif args[0] in ("pin", "own"):
        out = (pin if args[0] == "pin" else own)(reg, args[1])
        log("worlds: pinned " + ", ".join(out))
        print("\n".join(out))
    else:
        fetch(reg, args[1], sys.stdin.read())


if __name__ == "__main__":
    main(sys.argv[1:])
