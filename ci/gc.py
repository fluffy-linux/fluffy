#!/usr/bin/env python3
"""ci/gc.py [--apply] [--keep N] [--grace-days D] [--branch NAME]
         [--max-minutes M] [--pipeline ORG/SLUG]

The binary cache's garbage collector (the user's design, 2026-11-29).  It
keeps:
  - the roots: for each mode (cross, native), the N (10) newest world
    manifests of the branch (🐶) and the one its moving tag names, with
    every image their rows name: a tag <pkg>.<recipe-checksum>, or that
    with .built, .checked or .tree (the deferred checks' tree), whose
    recipe checksum is a row's;
  - anything created or tagged in the last D (3) days: a running or recent
    build's .built, .checked and .tree images, and worlds of other branches
    while they are new.  Three days is far longer than a build (at most 12
    hours a step) and leaves a failed build's images for the fix that
    follows it, over a weekend.
and deletes every other version of the package (an OCI manifest and its
tags; GitHub then drops the blobs no version uses).  GHCR can't delete a
tag on its own, so a version kept keeps all its tags.

A world counts only by its signed manifest: its fstab and signature are
fetched, the signature checked against the trusted keys (fluffyci.world),
and its branch, mode, commit and time read from the signed header.

Without --apply it deletes nothing, and prints what it would delete
(version, digest, date, tags), with counts.  It needs FLUFFY_CACHE_REGISTRY;
FLUFFY_CACHE_TOKEN_FILE, a token that may list (and, for --apply, delete)
the package's versions through GitHub's API: in CI the job's GITHUB_TOKEN,
the fluffy repository being an admin of the package.  Without a token, a
dry run lists the registry's tags anonymously instead: versions with no
tag can't be seen that way, and none can be deleted.

It never deletes while the pipeline (fluffy-linux/fluffy) has a build
running or scheduled, as the public pipeline's page says: it stops at
once, and --apply exits without deleting when it can't tell.  It looks
again every 5 minutes while deleting.  Deletes are paced (one a second at
most), and wait out GitHub's rate limits; a version already gone counts as
deleted, so a run cut short (--max-minutes) or failed is simply run again.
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
from fluffyci import registry, world  # noqa: E402

WORLD_TAG = re.compile(r"world\.([0-9a-f]{40}|branch-[0-9a-f]+)(\.cross)?")


def busy(pipeline):
    """0 when the pipeline has no build running or scheduled, 10 when it
    has, 2 when its page doesn't say."""
    status, _, body = registry.request(f"https://buildkite.com/{pipeline}.json", {"Accept": "application/json"})
    try:
        d = json.loads(body) if status == 200 else {}
        running, scheduled = int(d["running_builds_count"]), int(d["scheduled_builds_count"])
    except (ValueError, KeyError, TypeError):
        log(f"gc: {pipeline}'s page (HTTP {status}) doesn't say what it is running")
        return 2
    log(f"gc: {pipeline}: {running} builds running, {scheduled} scheduled")
    return 10 if running or scheduled else 0


def versions(reg, token):
    """[(id, digest, time, [tag...])] of every version, and the manifests
    read on the way ({digest: manifest}).  The time is the newest of its
    created and updated times (without a token, the manifest's own
    creation time, or now)."""
    rows, manifests = [], {}
    if token:
        org, package = reg.repo.split("/", 1)
        base = f"/orgs/{org}/packages/container/{urllib.parse.quote(package, safe='')}"
        status, _, body = registry.github(token, base)
        if status != 200:
            sys.exit(f"gc: GET {base}: HTTP {status}")
        count = json.loads(body).get("version_count")
        page = 1
        while True:
            status, _, body = registry.github(token, f"{base}/versions?per_page=100&page={page}")
            if status != 200:
                sys.exit(f"gc: GET {base}/versions page {page}: HTTP {status}")
            got = json.loads(body)
            if not got:
                break
            for v in got:
                t = max(registry.epoch(v.get("created_at")) or 0, registry.epoch(v.get("updated_at")) or 0)
                tags = ((v.get("metadata") or {}).get("container") or {}).get("tags") or []
                rows.append((str(v["id"]), v["name"], t, tags))
            page += 1
        if count is not None and count != len(rows):
            sys.exit(f"gc: the package has {count} versions, but {len(rows)} were listed")
        log(f"gc: {len(rows)} versions, from GitHub's API")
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
            rows.append(("-", digest, t, ts))
        log(f"gc: {len(tags)} tags of {len(rows)} versions, from the registry (versions without a tag can't be seen)")
    for _, _, _, ts in rows:
        for t in ts:
            if not re.fullmatch(r"[A-Za-z0-9_][A-Za-z0-9._-]{0,127}", t):
                sys.exit(f"gc: a tag that isn't one: {t!r}")
    return rows, manifests


def worlds(reg, rows, manifests, tmp):
    """[(digest, created, mode, branch, commit, fstab file)] of every
    version with a world tag whose manifest is a signed world manifest."""
    out = []
    for vid, digest, t, ts in rows:
        if not any(WORLD_TAG.fullmatch(x) for x in ts):
            continue
        m = manifests.get(digest) or reg.manifest(digest)[1]
        layer = {l.get("mediaType"): l.get("digest", "") for l in m.get("layers") or []}
        fstab, sig = layer.get("application/vnd.fluffy.fstab"), layer.get("application/vnd.fluffy.signify")
        if m.get("artifactType") != "application/vnd.fluffy.world.v1" or not fstab or not sig:
            log(f"gc: {digest} has a world tag, but isn't a world manifest: not one of the roots")
            continue
        f = os.path.join(tmp, "world-" + digest.removeprefix("sha256:"))
        reg.blob(fstab, f)
        reg.blob(sig, f + ".sig")
        head = world.verify(f, f + ".sig")
        if head is None:
            log(f"gc: {digest} is no world manifest signed by a trusted key: not one of the roots")
            continue
        out.append((digest, registry.epoch(head["created"]), head["mode"], head["branch"], head["commit"], f))
    return out


def delete(token, registry_name, ids, deadline, pipeline):
    """Delete the versions ids: 0, or 10 when the pipeline starts a build,
    2 when that can't be told, 1 when a delete failed."""
    org, package = registry_name.split("/", 1)[1].split("/", 1)
    base = f"/orgs/{org}/packages/container/{urllib.parse.quote(package, safe='')}/versions"
    done = gone = failed = 0
    checked = 0
    for i, vid in enumerate(ids):
        if deadline and time.time() >= deadline:
            log(f"gc: out of time: {len(ids) - i} versions left for the next run")
            break
        if time.time() - checked >= 300:
            b = busy(pipeline)
            if b:
                log(f"gc: stopping, {len(ids) - i} versions left")
                return b
            checked = time.time()
        started = time.time()
        status, _, body = registry.github(token, f"{base}/{vid}", "DELETE")
        if status == 204:
            done += 1
        elif status == 404:
            gone += 1
        elif status == 401:
            sys.exit("gc: DELETE: the token was refused (HTTP 401)")
        else:
            failed += 1
            log(f"gc: DELETE version {vid}: HTTP {status}: {body[:200].decode(errors='replace')}")
        if (i + 1) % 100 == 0:
            log(f"gc: {i + 1} of {len(ids)}: {done} deleted, {gone} gone already, {failed} failed")
        time.sleep(max(0, 1 - (time.time() - started)))
    log(f"gc: {done} deleted, {gone} gone already, {failed} failed, of {len(ids)}")
    return 1 if failed else 0


def options():
    """The command line's options, checked; the numbers as ints."""
    usage = ("Usage: ci/gc.py [--apply] [--keep N] [--grace-days D] [--branch NAME] "
             "[--max-minutes M] [--pipeline ORG/SLUG]")
    ap = argparse.ArgumentParser(usage=usage)
    ap.add_argument("--apply", action="store_true")
    ap.add_argument("--keep", default="10")
    ap.add_argument("--grace-days", default="3")
    ap.add_argument("--branch", default="🐶")
    ap.add_argument("--max-minutes", default="0")
    ap.add_argument("--pipeline", default="fluffy-linux/fluffy")
    a = ap.parse_args()
    if not re.fullmatch(r"[0-9]+", a.keep) or int(a.keep) < 1:
        fatal("gc: --keep needs a number of worlds, at least 1")
    if not re.fullmatch(r"[0-9]+", a.grace_days):
        fatal("gc: --grace-days needs a number of days")
    if not re.fullmatch(r"[0-9]+", a.max_minutes):
        fatal("gc: --max-minutes needs a number of minutes (0: no limit)")
    if not re.fullmatch(r"[A-Za-z0-9_-]+/[A-Za-z0-9_-]+", a.pipeline):
        fatal("gc: --pipeline needs ORG/SLUG")
    if not a.branch:
        fatal("gc: --branch needs a name")
    a.keep, a.grace_days, a.max_minutes = int(a.keep), int(a.grace_days), int(a.max_minutes)
    return a


def roots_of(reg, rows, manifests, tmp, branch, keep):
    """The roots, {digest: (mode, commit, fstab file)}: per mode, the
    branch's keep newest worlds and the one its moving tag names."""
    tags_of = {digest: ts for _, digest, _, ts in rows}
    moving_tag = {world.branch_tag(branch, mode): mode for mode in ("cross", "native")}
    moving = {}
    for _, digest, _, ts in rows:
        for t in ts:
            if t in moving_tag:
                moving[moving_tag[t]] = digest
    roots, mode_n = {}, {}
    for digest, created, mode, wbranch, rev, f in sorted(
            worlds(reg, rows, manifests, tmp), key=lambda w: (-w[1], "\t".join(map(str, w)))):
        if world.commit_tag(rev, mode) not in tags_of.get(digest, []):
            continue
        if wbranch == branch and mode_n.get(mode, 0) < keep or moving.get(mode) == digest:
            roots[digest] = (mode, rev, f)
            if wbranch == branch:
                mode_n[mode] = mode_n.get(mode, 0) + 1
    for mode in ("cross", "native"):
        t = ", and the one its tag names" if moving.get(mode) else ""
        log(f"gc: {branch}'s {mode} worlds kept: {mode_n.get(mode, 0)}{t}")
    return roots


def recipes_of(roots):
    """The recipe checksums the roots' rows name.  Reading them out of the
    rows is interim, until the installer owns the lines (NOTES, "The
    installer"): elsewhere ci/ treats a line as opaque."""
    keep_chk, keep_img = set(), set()
    for digest, (mode, rev, f) in roots.items():
        what, n = f"world.{rev} ({mode})", 0
        with open(f, encoding="utf-8") as fh:
            for line in fh.read().split("\n"):
                if not line or line.startswith("#"):
                    continue
                chk = re.search(r"X-fluffy\.recipe-checksum=([0-9a-f]{64})", line)
                img = re.search(r"X-fluffy\.image-checksum=([0-9a-f]{64})", line)
                if not chk:
                    fatal(f"gc: {what} has a row without a recipe checksum: {line}")
                if not img:
                    fatal(f"gc: {what} has a row without an image checksum: {line}")
                keep_chk.add(chk.group(1))
                keep_img.add(img.group(1))
                n += 1
        if not n:
            fatal(f"gc: {what} has no rows")
    log(f"gc: the kept worlds name {len(keep_chk)} recipes, {len(keep_img)} images")
    return keep_chk


def doomed(rows, roots, keep_chk, grace_days, apply):
    """The ids of the versions to delete: neither a root, nor tagged for a
    recipe the roots name, nor of the last grace_days days; each printed,
    and counted by its tags' kinds."""
    cutoff = int(time.time()) - grace_days * 86400
    n_tags = n_root = n_recent = n_del = n_del_untagged = n_del_tags = 0
    del_kind, vetted_chk, todo = {}, set(), []
    for vid, digest, t, ts in rows:
        kept = "root" if digest in roots else ""
        for tag in ts:
            n_tags += 1
            m = re.fullmatch(r".+\.([0-9a-f]{64})(\.(built|checked|tree))?", tag)
            if m and m.group(1) in keep_chk:
                kept = "root"
                if not m.group(2):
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
            if WORLD_TAG.fullmatch(tag):
                kind = "world"
            elif re.fullmatch(r".+\.[0-9a-f]{64}", tag):
                kind = "vetted"
            elif m := re.fullmatch(r".+\.[0-9a-f]{64}\.(built|checked|tree)", tag):
                kind = m.group(1)
            elif re.fullmatch(r".+\.[0-9a-f]{64}\.b[0-9a-f-]{36}", tag):
                kind = "b-build-id"
            else:
                kind = "other"
            del_kind[kind] = del_kind.get(kind, 0) + 1
        todo.append(vid)
        print(f"delete {vid} {digest} {time.strftime('%Y-%m-%d', time.gmtime(t))} {','.join(ts) or '-'}", flush=True)
    missing = len(keep_chk) - len(vetted_chk)
    if missing > 0:
        log(f"gc: {missing} of the kept recipes have no vetted image in the cache")
    kinds = "".join(f", {k} {del_kind[k]}" for k in
                    ("vetted", "built", "checked", "tree", "b-build-id", "world", "other") if k in del_kind)
    log(f"gc: {len(rows)} versions, {n_tags} tags: kept {n_root + n_recent} "
        f"({n_root} by the worlds kept, {n_recent} of the last {grace_days} days)")
    log(f"gc: {'deleting' if apply else 'would delete'} {n_del} versions ({n_del_untagged} untagged), {n_del_tags} tags{kinds}")
    return todo


def main():
    a = options()
    name = os.environ.get("FLUFFY_CACHE_REGISTRY")
    if not name:
        fatal("gc: FLUFFY_CACHE_REGISTRY names no cache")
    token_file = os.environ.get("FLUFFY_CACHE_TOKEN_FILE")
    token = None
    if token_file:
        if not os.access(token_file, os.R_OK):
            fatal("gc: can't read FLUFFY_CACHE_TOKEN_FILE")
        token = registry.read_token(token_file)
    elif a.apply:
        fatal("gc: --apply needs FLUFFY_CACHE_TOKEN_FILE, a token that can delete the package's versions")

    section("BUILDS")
    b = busy(a.pipeline)
    if b == 10:
        if a.apply:
            log(f"gc: skipped: {a.pipeline} has a build running or scheduled")
            return
        log(f"gc: {a.pipeline} has a build running or scheduled: --apply would stop here")
    elif b:
        if a.apply:
            fatal(f"gc: can't tell whether {a.pipeline} has a build running")
        log(f"gc: can't tell whether {a.pipeline} has a build running: --apply would stop here")

    reg = registry.Registry(name, token)
    with tempfile.TemporaryDirectory() as tmp:
        section("LIST")
        rows, manifests = versions(reg, token)
        roots = roots_of(reg, rows, manifests, tmp, a.branch, a.keep)
        if not roots:
            if a.apply:
                fatal(f"gc: no world manifest of {a.branch} in the cache: nothing deleted "
                      f"(it would keep only the last {a.grace_days} days)")
            log(f"gc: no world manifest of {a.branch} in the cache: --apply would refuse")
        keep_chk = recipes_of(roots)

    todo = doomed(rows, roots, keep_chk, a.grace_days, a.apply)
    if not a.apply or not todo:
        return
    section("DELETE")
    deadline = int(time.time()) + a.max_minutes * 60 if a.max_minutes else 0
    rc = delete(token, name, todo, deadline, a.pipeline)
    if rc == 10:
        log(f"gc: stopped: {a.pipeline} has a build running or scheduled")
    elif rc == 2:
        fatal(f"gc: stopped: can't tell whether {a.pipeline} has a build running")
    elif rc:
        fatal("gc: some deletes failed (run it again)")


if __name__ == "__main__":
    main()
