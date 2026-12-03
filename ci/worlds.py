#!/usr/bin/env python3
"""ci/worlds.py pin DIR | fetch DIR: a native build's two worlds, pinned
once by its plan step, before any step runs, and the same for every step
after it (see NOTES, "Native builds and dependency cycles": rule A,
pinned at plan time).

pin DIR: native-1, the native world the branch's tag
(world.branch-<hex>) names, by its own tag, world.<commit>, which never
moves (the same manifest, or fatal); and cross, this commit's cross world
(world.<BUILDKITE_COMMIT>.cross), published by the cross build that
started this one.  Each is fetched and verified (fluffyci.world.fetch:
signed by a trusted key, its header the tag's mode and commit, native-1's
of the branch), into DIR/native-1.fstab and DIR/cross.fstab, beside its
signature (.sig); and the record, a line "NAME TAG DIGEST" per world (its
manifest's digest), printed, which the plan step stores as the build's
meta-data worlds.  With no native world of the branch yet (bootstrap),
native-1 is left out.

fetch DIR: the worlds of the record (stdin), by their manifests'
digests, fetched and verified again into DIR, as pin leaves them.

Environment: FLUFFY_CACHE_REGISTRY, and FLUFFY_CACHE_TOKEN_FILE if it is
read with a token; BUILDKITE_BRANCH and BUILDKITE_COMMIT (pin).
"""
import os
import re
import sys

sys.dont_write_bytecode = True
sys.path.insert(0, os.path.dirname(os.path.realpath(__file__)))
from fluffyci import fatal, log  # noqa: E402
from fluffyci import registry, world  # noqa: E402

RECORD = re.compile(r"(native-1|cross) (" + world.TAG.pattern + r") (sha256:[0-9a-f]{64})")


def want(tag):
    """The header a world of tag must have: its commit and mode."""
    m = world.TAG.fullmatch(tag)
    if not m or m.group(1).startswith("branch-"):
        fatal(f"worlds: {tag} is not a commit's world")
    return {"commit": m.group(1), "mode": "cross" if m.group(2) else "native"}


def pin(reg, d):
    commit, branch = os.environ.get("BUILDKITE_COMMIT", ""), os.environ.get("BUILDKITE_BRANCH", "")
    if not re.fullmatch(r"[0-9a-f]{40}", commit) or not branch:
        fatal("worlds: pin needs BUILDKITE_COMMIT (a SHA-1 commit) and BUILDKITE_BRANCH")
    out = []
    btag = world.branch_tag(branch, "native")
    status, _, _ = reg.get(f"manifests/{btag}", registry.MANIFEST_TYPES)
    if status == 200:
        digest, head = world.fetch(reg, btag, os.path.join(d, "native-1.fstab"), {"mode": "native", "branch": branch})
        tag = world.commit_tag(head["commit"], "native")
        if reg.manifest(tag)[0] != digest:
            fatal(f"worlds: {btag} names a world that isn't {tag}'s")
        out.append(f"native-1 {tag} {digest}")
    elif status == 404:
        log(f"worlds: no native world of {branch} ({btag}): bootstrap, no native-1")
    else:
        fatal(f"worlds: GET manifest {btag}: HTTP {status}")
    tag = world.commit_tag(commit, "cross")
    digest, _ = world.fetch(reg, tag, os.path.join(d, "cross.fstab"), want(tag))
    out.append(f"cross {tag} {digest}")
    return out


def fetch(reg, d, record):
    out = []
    for line in record.split("\n"):
        if not line:
            continue
        m = RECORD.fullmatch(line)
        if not m:
            fatal(f"worlds: not a pinned world: {line!r}")
        name, tag, digest = m.group(1), m.group(2), m.group(5)
        if world.fetch(reg, digest, os.path.join(d, name + ".fstab"), want(tag))[0] != digest:
            fatal(f"worlds: {digest} is not the manifest fetched")
        out.append(name)
    if "cross" not in out:
        fatal("worlds: no cross world pinned")


def main(args):
    if len(args) != 2 or args[0] not in ("pin", "fetch") or not os.path.isdir(args[1]):
        fatal(f"Usage: {sys.argv[0]} pin|fetch <directory>")
    name, token_file = os.environ.get("FLUFFY_CACHE_REGISTRY"), os.environ.get("FLUFFY_CACHE_TOKEN_FILE") or None
    if not name:
        fatal("worlds: FLUFFY_CACHE_REGISTRY names no cache")
    reg = registry.Registry(name, token_file, what="worlds")
    if args[0] == "pin":
        out = pin(reg, args[1])
        log("worlds: pinned " + ", ".join(out))
        print("\n".join(out))
    else:
        fetch(reg, args[1], sys.stdin.read())


if __name__ == "__main__":
    main(sys.argv[1:])
