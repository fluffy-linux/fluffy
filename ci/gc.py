#!/usr/bin/env python3
"""ci/gc.py [--apply] [--keep N] [--grace-days D] [--branch NAME]
         [--max-minutes M]

The binary cache's garbage collector.  It keeps:
  - the roots: for each world a build publishes (fluffyci.world.WORLDS:
    each machine's cross world, and each platform's native world and light
    one), the N (10) newest vetted world manifests of the branch (main),
    each tagged commit-<commit>.<platform>[.cross|.light], and the one its
    moving tag (<branch>.<platform>[.cross|.light]) names (a light world,
    never vetted, is a root by its moving tag alone), with every image
    their rows name: a tag <recipe-checksum>, or that with .built, .checked
    or .tree (the deferred checks' tree), and a part's (PARTS),
    <recipe-checksum>-PART and its .built, whose recipe checksum is a
    row's.  A world is vetted when every row's
    recipe is (its tag <recipe-checksum> is there: promote vets a
    recipe's parts before it, so its own tag stands for them): a held
    native world whose install test failed is not, and is no root (the
    owner: "A failing package has no need to stay"), nor does it take a
    vetted world's place among the N;
  - the indexes joining a commit's worlds (commit-<commit>, and the
    branch's, <branch>: ci/promote.py --join) that name a root;
  - the compile cache of each package of a root (registry.cache_tag: the
    branch's, of the root's architecture and mode), however old: its one
    tag moves at every build of the package, passed or not.  A package no
    root has any more, its cache goes with its images;
  - anything created or tagged in the last D (3) days: a running or recent
    build's .built, .checked and .tree images, and worlds of other branches
    while they are new.  Three days is far longer than a build (a step's
    limit is 4 hours, ci/pipeline.py's) and leaves a failed build's images
    for the fix that follows it, over a weekend.
and deletes every other version of the package (an OCI manifest and its
tags; GitHub then drops the blobs no version uses).  GHCR can't delete a
tag on its own, so a version kept keeps all its tags.

A world counts only by its signed manifest: its fstab and signature are
fetched, the signature checked against the trusted keys (fluffyci.world),
and its branch, mode, commit and time read from the signed header.  The
tags before 2026-12-15's (world.<commit>[.cross].<arch>,
world.branch-<hex>...) are no world's tags: a version that has no other
is swept once its grace is over, as any other (the user, 2026-12-15:
"old world.* tags simply stop moving; gc ages them out").

Without --apply it deletes nothing, and prints what it would delete
(version, digest, date, tags), with counts.  It needs FLUFFY_CACHE_REGISTRY;
FLUFFY_CACHE_TOKEN_FILE, a token that may list (and, for --apply, delete)
the package's versions through GitHub's API: in CI the job's GITHUB_TOKEN,
the fluffy repository being an admin of the package.  Without a token, a
dry run lists the registry's tags anonymously instead: versions with no
tag can't be seen that way, and none can be deleted.

No build runs while it does: its step holds the builds' lock
(.buildkite/gc.yml, concurrency group fluffy/ci), so it starts once the
build running is done, and a build pushed meanwhile waits for it.  Only
the last steps of a build that was stopped may still push something: then
the versions are listed again (LISTINGS).
Deletes are paced (one a second at most), and wait out GitHub's rate
limits; a version already gone counts as deleted, so a run cut short
(--max-minutes) or failed is simply run again.  Either way it fails: a
cache that grows faster than it is cleaned isn't to look clean (the user,
2026-12-31; until then a run left 32,000 versions and passed).
It refuses to delete anything when it finds no world manifest of the
branch at all: that would keep only the last few days.
"""
import argparse
import concurrent.futures
import json
import os
import re
import sys
import tempfile
import time
import urllib.parse

# The package beside this script (python3 -I leaves the script's directory
# out of sys.path); no bytecode: run as root, it would leave root's files
# in the checkout, which the agent's next job could not clean.
sys.dont_write_bytecode = True
sys.path.insert(0, os.path.dirname(os.path.realpath(__file__)))
from fluffyci import fatal, log, section  # noqa: E402
from fluffyci import fstab, registry, world  # noqa: E402

# How often the versions are listed at most (some minutes each time), until
# nothing is pushed meanwhile.
LISTINGS = 3
# A recipe's tag: vetted, or CI's own; its own package's, or a part's
# (group 2, the part; group 3, the kind).
RECIPE_TAG = re.compile(r"([0-9a-f]{64})(?:-(" + registry.PART + r"))?(?:\.(" + "|".join(registry.TAG_KINDS) + "))?")


def package_path(reg):
    """The registry's package in GitHub's API (/orgs/ORG/packages/...)."""
    org, package = reg.repo.split("/", 1)
    return f"/orgs/{org}/packages/container/{urllib.parse.quote(package, safe='')}"


def listed(reg, base):
    """(count, [(id, digest, time, [tag...])]): how many versions GitHub's API
    says that the package has, and then, page after page, which."""
    status, _, body = reg.github(base)
    if status != 200:
        fatal(f"gc: GET {base}: HTTP {status}")
    count, vers, page = json.loads(body).get("version_count"), [], 1
    while True:
        status, _, body = reg.github(f"{base}/versions?per_page=100&page={page}")
        if status != 200:
            fatal(f"gc: GET {base}/versions page {page}: HTTP {status}")
        got = json.loads(body)
        if not got:
            return count, vers
        for v in got:
            t = max(registry.epoch(v.get("created_at")) or 0, registry.epoch(v.get("updated_at")) or 0)
            tags = ((v.get("metadata") or {}).get("container") or {}).get("tags") or []
            vers.append((str(v["id"]), v["name"], t, tags))
        page += 1


def versions(reg):
    """[(id, digest, time, [tag...])] of every version, and the manifests
    read on the way ({digest: manifest}).  The time is the newest of its
    created and updated times (without a token, the manifest's own
    creation time, or now)."""
    vers, manifests = [], {}
    if reg.token:
        # A build that was stopped has lost the lock at once, but its last
        # steps still push what they have (their compile caches).  Versions
        # shift from page to page then, and one can be listed twice, or not at
        # all, which might be a root's.  So a list counts only when each
        # version is in it once and they are as many as the package had when
        # it was begun; else it is made again, some minutes later.
        for again in range(LISTINGS - 1, -1, -1):
            count, vers = listed(reg, package_path(reg))
            if count == len(vers) == len({v[0] for v in vers}):
                break
            said = f"gc: the package has {count} versions, but {len(vers)} were listed"
            if not again:
                fatal(f"{said}, {LISTINGS} times")
            log(f"{said}: something was pushed meanwhile; listed again")
        log(f"gc: {len(vers)} versions, from GitHub's API")
    else:
        tags = reg.tags()
        with concurrent.futures.ThreadPoolExecutor(16) as pool:
            got = list(pool.map(reg.manifest, tags))
        by = {}
        for tag, (digest, m) in zip(tags, got):
            manifests[digest] = m
            by.setdefault(digest, []).append(tag)
        now = int(time.time())
        for digest, ts in by.items():
            # A manifest without a creation time counts as new: kept.
            t = registry.epoch((manifests[digest].get("annotations") or {}).get("org.opencontainers.image.created")) or now
            vers.append(("-", digest, t, ts))
        log(f"gc: {len(tags)} tags of {len(vers)} versions, from the registry (versions without a tag can't be seen)")
    for _, _, _, ts in vers:
        for t in ts:
            if not re.fullmatch(r"[A-Za-z0-9_][A-Za-z0-9._-]{0,127}", t):
                fatal(f"gc: a tag that isn't one: {t!r}")
    return vers, manifests


def world_tag(t, branch):
    """Whether t is a world's tag: "platform", a platform's world's;
    "index", an index's, a commit's or the branch's (a name of a branch
    no build made is no world's: the registry's old b<build-id> tags);
    else None."""
    m = world.TAG.fullmatch(t)
    if not m:
        return None
    if m.group("platform"):
        return "platform"
    return "index" if m.group("name").startswith("commit-") or m.group("name") == branch else None


def worlds(reg, vers, manifests, tmp):
    """[(digest, created, mode, branch, commit, fstab file)] of every
    version with an architecture's world tag whose manifest is a signed
    world manifest."""
    out = []
    for vid, digest, t, ts in vers:
        if not any(world_tag(x, None) == "platform" for x in ts):
            continue
        f = os.path.join(tmp, "world-" + digest.removeprefix("sha256:"))
        got = world.get(reg, digest, f, manifests.get(digest))
        if not got:
            log(f"gc: {digest} has a world tag, but is no world manifest signed by a trusted key: not one of the roots")
            continue
        head = got[1]
        out.append((digest, registry.epoch(head["created"]), head["mode"], head["branch"], head["commit"], f))
    return out


def delete(reg, ids, deadline):
    """Delete the versions ids: what kept it from deleting all, or None."""
    base = package_path(reg) + "/versions"
    done = gone = failed = left = 0
    for i, vid in enumerate(ids):
        if deadline and time.time() >= deadline:
            left = len(ids) - i
            break
        started = time.time()
        status, _, body = reg.github(f"{base}/{vid}", "DELETE")
        if status == 204:
            done += 1
        elif status == 404:
            gone += 1
        elif status == 401:
            fatal("gc: DELETE: the token was refused (HTTP 401)")
        else:
            failed += 1
            log(f"gc: DELETE version {vid}: HTTP {status}: {body[:200].decode(errors='replace')}")
        if (i + 1) % 100 == 0:
            log(f"gc: {i + 1} of {len(ids)}: {done} deleted, {gone} gone already, {failed} failed")
        time.sleep(max(0, 1 - (time.time() - started)))
    log(f"gc: {done} deleted, {gone} gone already, {failed} failed, of {len(ids)}")
    if failed:
        return f"{failed} deletes failed (run it again)"
    if left:
        return f"out of time: {left} versions left for the next run"
    return None


def options():
    """The command line's options, checked; the numbers as ints."""
    usage = "Usage: ci/gc.py [--apply] [--keep N] [--grace-days D] [--branch NAME] [--max-minutes M]"
    ap = argparse.ArgumentParser(usage=usage)
    ap.add_argument("--apply", action="store_true")
    ap.add_argument("--keep", default="10")
    ap.add_argument("--grace-days", default="3")
    ap.add_argument("--branch", default="main")
    ap.add_argument("--max-minutes", default="0")
    a = ap.parse_args()
    if not re.fullmatch(r"[0-9]+", a.keep) or int(a.keep) < 1:
        fatal("gc: --keep needs a number of worlds, at least 1")
    if not re.fullmatch(r"[0-9]+", a.grace_days):
        fatal("gc: --grace-days needs a number of days")
    if not re.fullmatch(r"[0-9]+", a.max_minutes):
        fatal("gc: --max-minutes needs a number of minutes (0: no limit)")
    if not a.branch:
        fatal("gc: --branch needs a name")
    a.keep, a.grace_days, a.max_minutes = int(a.keep), int(a.grace_days), int(a.max_minutes)
    return a


def roots_of(reg, vers, manifests, tmp, branch, keep):
    """The roots, {digest: (mode, architecture, commit, fstab file)}: per mode and
    platform, the branch's keep newest vetted worlds (every row's
    recipe vetted) and the one its moving tag names.  A world is a
    platform's by its commit's tag (its header doesn't say)."""
    tags_of = {digest: ts for _, digest, _, ts in vers}
    vetted = {m.group(1) for _, _, _, ts in vers for t in ts
              if (m := RECIPE_TAG.fullmatch(t)) and not m.group(2) and not m.group(3)}
    kinds = world.WORLDS
    moving_tag = {world.branch_tag(branch, *k): k for k in kinds}
    moving = {}
    for _, digest, _, ts in vers:
        for t in ts:
            if t in moving_tag:
                moving[moving_tag[t]] = digest
    roots, kind_n, unvetted = {}, {}, {}
    for digest, created, mode, wbranch, rev, f in sorted(
            worlds(reg, vers, manifests, tmp), key=lambda w: (-w[1], "\t".join(map(str, w)))):
        # (A light world's tag mode is light, whatever its header's.)
        k = next(((m, p) for m, p in kinds
                  if m in (mode, "light") and world.commit_tag(rev, m, p) in tags_of.get(digest, [])), None)
        if not k:
            continue
        if moving.get(k) == digest:
            roots[digest] = (mode, world.PLATFORMS[k[1]][1], rev, f)
        if wbranch != branch or kind_n.get(k, 0) >= keep:
            continue
        if not all(row["recipe"] in vetted for row in fstab.lines(f)):
            unvetted[k] = unvetted.get(k, 0) + 1
            continue
        roots[digest] = (mode, world.PLATFORMS[k[1]][1], rev, f)
        kind_n[k] = kind_n.get(k, 0) + 1
    for k in kinds:
        t = ", and the one its tag names" if moving.get(k) else ""
        u = f"; {unvetted[k]} not vetted, passed over" if unvetted.get(k) else ""
        log(f"gc: {branch}'s {k[0]} {k[1]} worlds kept: {kind_n.get(k, 0)}{t}{u}")
    return roots


def joined(reg, vers, manifests, roots, branch):
    """The indexes kept, {digest}: each version with an index's world tag
    (ci/promote.py --join) whose manifest is an index naming a root."""
    out = set()
    for _, digest, _, ts in vers:
        if not any(world_tag(t, branch) == "index" for t in ts):
            continue
        m = manifests.get(digest) or reg.manifest(digest)[1]
        if m.get("mediaType") == "application/vnd.oci.image.index.v1+json" and \
                any(e.get("digest") in roots for e in m.get("manifests") or []):
            out.add(digest)
    log(f"gc: the indexes of the kept worlds: {len(out)}")
    return out


def named_by(roots, branch):
    """What the roots' rows name (fluffyci.fstab): the recipe checksums,
    and the tags of their packages' compile caches."""
    keep_chk, keep_img, keep_cache = set(), set(), set()
    for mode, arch, rev, f in roots.values():
        what, rows = f"world.{rev} ({mode})", fstab.lines(f)
        for row in rows:
            if not row["recipe"]:
                fatal(f"gc: {what} has a row without a recipe checksum: {row['source']}")
            if not row["image"]:
                fatal(f"gc: {what} has a row without an image checksum: {row['source']}")
            keep_chk.add(row["recipe"])
            keep_img.add(row["image"])
            keep_cache.add(registry.cache_tag(branch, arch, mode, row["package"]))
        if not rows:
            fatal(f"gc: {what} has no rows")
    log(f"gc: the kept worlds name {len(keep_chk)} recipes, {len(keep_img)} images")
    return keep_chk, keep_cache


def doomed(vers, roots, keep_chk, keep_cache, grace_days, apply, branch):
    """The ids of the versions to delete: neither a root (or an index of
    one), nor tagged for a recipe the roots name or as the compile cache
    of a package of theirs, nor of the last grace_days days; each printed, and counted by its tags' kinds."""
    cutoff = int(time.time()) - grace_days * 86400
    n_tags = n_root = n_recent = n_del = n_del_untagged = n_del_tags = 0
    del_kind, vetted_chk, todo = {}, set(), []
    for vid, digest, t, ts in vers:
        kept = "root" if digest in roots else ""
        for tag in ts:
            n_tags += 1
            if tag in keep_cache:
                kept = "root"
            m = RECIPE_TAG.fullmatch(tag)
            if m and m.group(1) in keep_chk:
                kept = "root"
                if not m.group(2) and not m.group(3):
                    vetted_chk.add(m.group(1))
        if not kept and t >= cutoff:
            kept = "recent"
        if kept == "root":
            n_root += 1
            continue
        if kept == "recent":
            n_recent += 1
            continue
        n_del += 1
        if not ts:
            n_del_untagged += 1
        for tag in ts:
            n_del_tags += 1
            if world_tag(tag, branch):
                kind = "world"
            elif m := RECIPE_TAG.fullmatch(tag):
                kind = m.group(3) or "vetted"
            elif tag.startswith("cache."):
                kind = "cache"
            else:
                kind = "other"
            del_kind[kind] = del_kind.get(kind, 0) + 1
        todo.append(vid)
        print(f"delete {vid} {digest} {time.strftime('%Y-%m-%d', time.gmtime(t))} {','.join(ts) or '-'}", flush=True)
    missing = len(keep_chk) - len(vetted_chk)
    if missing > 0:
        log(f"gc: {missing} of the kept recipes have no vetted image in the cache")
    kinds = "".join(f", {k} {del_kind[k]}" for k in
                    ("vetted", "built", "checked", "tree", "world", "cache", "other") if k in del_kind)
    log(f"gc: {len(vers)} versions, {n_tags} tags: kept {n_root + n_recent} "
        f"({n_root} by the worlds kept, {n_recent} of the last {grace_days} days)")
    log(f"gc: {'deleting' if apply else 'would delete'} {n_del} versions ({n_del_untagged} untagged), {n_del_tags} tags{kinds}")
    return todo


def main():
    a = options()
    name = os.environ.get("FLUFFY_CACHE_REGISTRY")
    if not name:
        fatal("gc: FLUFFY_CACHE_REGISTRY names no cache")
    token_file = os.environ.get("FLUFFY_CACHE_TOKEN_FILE")
    if token_file:
        if not os.access(token_file, os.R_OK):
            fatal("gc: can't read FLUFFY_CACHE_TOKEN_FILE")
    elif a.apply:
        fatal("gc: --apply needs FLUFFY_CACHE_TOKEN_FILE, a token that can delete the package's versions")

    reg = registry.Registry(name, token_file, what="gc")
    with tempfile.TemporaryDirectory() as tmp:
        section("LIST")
        vers, manifests = versions(reg)
        roots = roots_of(reg, vers, manifests, tmp, a.branch, a.keep)
        if not roots:
            if a.apply:
                fatal(f"gc: no world manifest of {a.branch} in the cache: nothing deleted "
                      f"(it would keep only the last {a.grace_days} days)")
            log(f"gc: no world manifest of {a.branch} in the cache: --apply would refuse")
        keep_chk, keep_cache = named_by(roots, a.branch)
        indexes = joined(reg, vers, manifests, roots, a.branch)

    todo = doomed(vers, {**roots, **dict.fromkeys(indexes)}, keep_chk, keep_cache, a.grace_days, a.apply, a.branch)
    if not a.apply or not todo:
        return
    section("DELETE")
    deadline = int(time.time()) + a.max_minutes * 60 if a.max_minutes else 0
    wrong = delete(reg, todo, deadline)
    if wrong:
        fatal(f"gc: {wrong}")


if __name__ == "__main__":
    main()
