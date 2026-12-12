#!/usr/bin/env python3
"""ci/worlds.py pin DIR | own DIR | fetch DIR: a native build's two
worlds, pinned once by its plan step, before any step runs, and the same
for every step after it (see NOTES, "Native builds and dependency
cycles": rule A, pinned at plan time); or, for a verify build
(FLUFFY_VERIFY=1), the commit's own world.

Every world is this machine's architecture's (fluffyci.world.arch: a
phase of a build runs on its architecture's runners), its tags ending in
.<arch>.

pin DIR: native-1, the native world the branch's tag
(world.branch-<hex>.<arch>) names, by its own tag, world.<commit>.<arch>,
which never moves (the same manifest, or fatal); and cross, this commit's
cross world (world.<BUILDKITE_COMMIT>.cross.<arch>), published by this
commit's cross build.  Each is fetched and verified (fluffyci.world.fetch:
signed by a trusted key, its header the tag's mode and commit, native-1's
of the branch), into DIR/native-1.fstab and DIR/cross.fstab, beside its
signature (.sig); and the record, a line "NAME TAG DIGEST" per world (its
manifest's digest), printed, which the plan step stores as the build's
meta-data worlds.  With no native world of the branch yet (bootstrap),
native-1 is left out.

own DIR: a verify build's: this commit's own world, of the build's mode
(world.<BUILDKITE_COMMIT>.<arch>, or with CROSS
world.<BUILDKITE_COMMIT>.cross.<arch>),
the one being verified, into DIR/own.fstab; natively, also the two worlds
its build was pinned to, as its header names them (native-1, none at
bootstrap, and cross), so that every recipe checksum is that build's.
The record as pin prints it, with a line "own TAG DIGEST" first.

fetch DIR: the worlds of the record (stdin), by their manifests'
digests, fetched and verified again into DIR, as pin or own leaves them.

Environment: FLUFFY_CACHE_REGISTRY, read anonymously (the step runs
without sudo, and the token file is root's); BUILDKITE_BRANCH and
BUILDKITE_COMMIT (pin, own); CROSS (own).
"""
import os
import re
import sys

sys.dont_write_bytecode = True
sys.path.insert(0, os.path.dirname(os.path.realpath(__file__)))
from fluffyci import fatal, log  # noqa: E402
from fluffyci import registry, world  # noqa: E402

RECORD = re.compile(r"(own|native-1|cross) (?P<tag>" + world.TAG.pattern + r") (?P<digest>sha256:[0-9a-f]{64})")


def want(tag):
    """The header a world of tag must have: its commit and mode; tag must
    be this architecture's (its header doesn't say: its tag does)."""
    m = world.TAG.fullmatch(tag)
    if not m or m.group(1).startswith("branch-") or m.group(3) != world.arch():
        fatal(f"worlds: {tag} is not a commit's {world.arch()} world")
    return {"commit": m.group(1), "mode": "cross" if m.group(2) else "native"}


def pin(reg, d):
    commit, branch = os.environ.get("BUILDKITE_COMMIT", ""), os.environ.get("BUILDKITE_BRANCH", "")
    if not re.fullmatch(r"[0-9a-f]{40}", commit) or not branch:
        fatal("worlds: pin needs BUILDKITE_COMMIT (a SHA-1 commit) and BUILDKITE_BRANCH")
    out = []
    btag = world.branch_tag(branch, "native", world.arch())
    status, _, _ = reg.get(f"manifests/{btag}", registry.MANIFEST_TYPES)
    if status == 200:
        digest, head = world.fetch(reg, btag, os.path.join(d, "native-1.fstab"), {"mode": "native", "branch": branch})
        tag = world.commit_tag(head["commit"], "native", world.arch())
        if reg.manifest(tag)[0] != digest:
            fatal(f"worlds: {btag} names a world that isn't {tag}'s")
        out.append(f"native-1 {tag} {digest}")
    elif status == 404:
        log(f"worlds: no native world of {branch} ({btag}): bootstrap, no native-1")
    else:
        fatal(f"worlds: GET manifest {btag}: HTTP {status}")
    tag = world.commit_tag(commit, "cross", world.arch())
    digest, _ = world.fetch(reg, tag, os.path.join(d, "cross.fstab"), want(tag))
    out.append(f"cross {tag} {digest}")
    return out


def own(reg, d):
    commit = os.environ.get("BUILDKITE_COMMIT", "")
    if not re.fullmatch(r"[0-9a-f]{40}", commit):
        fatal("worlds: own needs BUILDKITE_COMMIT (a SHA-1 commit)")
    mode = "cross" if "CROSS" in os.environ else "native"
    tag = world.commit_tag(commit, mode, world.arch())
    digest, head = world.fetch(reg, tag, os.path.join(d, "own.fstab"), want(tag))
    out = [f"own {tag} {digest}"]
    if mode == "native":
        pins = [("native-1", head.get("native-1"), "native"), ("cross", head.get("cross"), "cross")]
        for name, c, m in pins:
            if c == "seed":
                fatal(f"worlds: {tag} was seeded (its native-1 its own build's seed, never published): "
                      "it can't be built again as it was")
            if c in (None, "-"):
                if name == "cross":
                    fatal(f"worlds: {tag}'s header names no cross world")
                continue
            t = world.commit_tag(c, m, world.arch())
            out.append(f"{name} {t} {world.fetch(reg, t, os.path.join(d, name + '.fstab'), want(t))[0]}")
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
        if world.fetch(reg, digest, os.path.join(d, name + ".fstab"), want(tag))[0] != digest:
            fatal(f"worlds: {digest} is not the manifest fetched")
        out.append(name)
    if "own" not in out and "cross" not in out:
        fatal("worlds: no cross world pinned")


def main(args):
    if len(args) != 2 or args[0] not in ("pin", "own", "fetch") or not os.path.isdir(args[1]):
        fatal(f"Usage: {sys.argv[0]} pin|own|fetch <directory>")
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
