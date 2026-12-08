#!/usr/bin/env python3
"""ci/promote.py [--hold] --rows FILE [WORLDS] RECIPE: the last step of a CI
build, after every check step and the boot test passed: every image of the
plan of RECIPE (a recipe file's path, as swbuild takes it) is vetted, all
at once (a commit is all or nothing), then the world's manifest is
published.  RECIPE must be a recipe named world, alone: a world's tags
mean the whole world, so nothing else is promoted.  WORLDS, natively:
--native-1 FSTAB (not at bootstrap) --cross FSTAB, the build's pinned
worlds (ci/worlds.py), whose plan it is.

--hold (a native world's, before its install test, which installs it by
its commit's tag): every image checked as for vetting, and the world's
manifest published as world.<commit> alone; nothing vetted, the branch's
tag not moved.  Nothing follows a commit's tag but that build's own
install test, so a world whose install test fails is never anyone's: the
same promote without --hold, once the install test has passed, vets it
and moves the branch's tag (its world.<commit> published already).  So
nothing of a half of a build is vetted until all of that half's tests
have passed (the user, 2026-12-06: no torn world).

The rows (FILE: the world's every line, its packages' rows, see ci/step)
name each image: each package of the plan (swbuild plan) has the row
naming its image's file, read through libmount (fluffyci.fstab), whose
recipe checksum its build step's swbuild worked out.  Each image must be
published as <recipe-checksum>.built and, when its recipe has a CHECK,
.checked, with that very image; any that isn't stops the promotion before
anything is vetted.  Vetting tags the .built version <recipe-checksum>,
the tag local builds look up; images vetted already are left as they are
(a vetted tag never moves, and must be the row's image).

The world manifest is the plan's fstab, written through libmount
(fluffyci.fstab), one row per package in plan order, after a header of
"# KEY VALUE" lines, its intro comment:

  # fluffy-world 2
  # commit <the commit built, in full>
  # created <its committer date, ISO 8601 UTC: 2026-11-29T12:34:56Z>
  # branch <the branch it was built on>
  # mode cross            (or native)
  # targets world
  /sw/acl-2.3.2.<sha256>.squashfs /sw/acl squashfs X-fluffy.needs="attr",X-fluffy.recipe-checksum=... 0 0

A native world's header goes on with what its build was pinned to and
took from where (fluffyci.world.NATIVE_KEYS), from its plan's from=:

  # native-1 <its commit, - at bootstrap, or seed: this build's own seed>
  # cross <its commit>
  # from-native-1 MOUNT,...
  # from-here MOUNT,...
  # from-cross MOUNT,...

the mount points its builds took from native-1, from this build and from
cross (- for none).

A row's image's file name carries its sha256, its blob (format 2; format
1 had it in an X-fluffy.image-checksum option).  "created" is the
commit's committer date, not the promotion's: a commit's world always says
the same, and an old commit's world published late is still old, which is
what the installer's refusal of a world older than the installed one
needs.  It is signed with signify (FLUFFY_WORLD_KEY_FILE; checked against
the trusted keys before it is published), and the two files are the
layers (application/vnd.fluffy.fstab, world.fstab; .signify,
world.fstab.sig) of an OCI artifact of type application/vnd.fluffy.world.v1,
whose annotations repeat the header (org.opencontainers.image.revision and
.created, vnd.fluffy.world.mode, .branch, .targets; a native world's
vnd.fluffy.world.native-1 and .cross), under two tags:

  world.<commit>[.cross]           this commit's world; never moved
  world.branch-<hex>[.cross]       the branch's newest world; moved forward

The branch's name is written as the hex of its UTF-8 bytes (OCI tags are
[A-Za-z0-9_][A-Za-z0-9._-]{0,127}): main's native world is
world.branch-6d61696e, its cross world world.branch-6d61696e.cross (🐶's,
the branch's name until 2026-12-06, world.branch-f09f90b6).  Only a
build of a branch publishes (BUILDKITE_BRANCH, not a pull request's), only
with a signing key, and the branch's tag moves only to a descendant of the
commit it names (or from one this checkout doesn't have: history
rewritten).

Environment: FLUFFY_CACHE_REGISTRY; FLUFFY_CACHE_TOKEN_FILE; CROSS, as for
the build; BUILDKITE_BRANCH, BUILDKITE_COMMIT, BUILDKITE_PULL_REQUEST;
FLUFFY_WORLD_KEY_FILE; FLUFFY_CI_SEEDED=1 in a seeded native half, whose
native-1 is its own seed (ci/step).
"""
import json
import os
import re
import subprocess
import sys
import tempfile

sys.dont_write_bytecode = True
sys.path.insert(0, os.path.dirname(os.path.realpath(__file__)))
import fluffyci  # noqa: E402
from fluffyci import fatal, log, section  # noqa: E402
from fluffyci import fstab, plan, registry, world  # noqa: E402

REPO = fluffyci.REPO


def git(*args, env=None):
    return subprocess.run(["git", "-c", f"safe.directory={REPO}", *args], cwd=REPO, env=env,
                          stdout=subprocess.PIPE, stderr=subprocess.DEVNULL, text=True)


def pinned(the_plan, worlds):
    """A native plan's NATIVE_KEYS (fluffyci.world.manifest's native):
    the pinned worlds' commits, their signed headers read again, and the
    mount points its builds took from each (from=); None for cross."""
    if the_plan["mode"] != "native":
        return None
    files = dict(zip(worlds[::2], worlds[1::2]))
    out = {}
    for name in ("native-1", "cross"):
        f = files.get("--" + name)
        if name == "native-1" and f and os.environ.get("FLUFFY_CI_SEEDED") == "1":
            # A seeded world's native-1: its own build's seed (ci/step), no
            # published world.
            out[name] = "seed"
            continue
        head = world.verify(f, f + ".sig") if f else None
        if f and head is None:
            fatal(f"promote: {f} is not a world manifest signed by a trusted key")
        if name == "cross" and not head:
            fatal("promote: a native world takes the cross world it was built with (--cross)")
        out[name] = head["commit"] if head else "-"
    took = {"native-1": set(), "here": set(), "cross": set()}
    for p in the_plan["packages"]:
        for f in p.get("from", []):
            mount, src = f.split(":", 1)
            took["here" if src.startswith("build:") else src].add(mount)
    for k, v in took.items():
        out["from-" + k] = ",".join(sorted(v)) or "-"
    return out


def publish(reg, packages, the_plan, native, hold):
    """The publish policy (see the module's doc): the vetted plan's world
    manifest published, and the branch's tag moved to it (not with hold),
    only for a build of a branch, with a signing key, of the commit checked
    out."""
    branch, pr = os.environ.get("BUILDKITE_BRANCH", ""), os.environ.get("BUILDKITE_PULL_REQUEST", "false")
    key = os.environ.get("FLUFFY_WORLD_KEY_FILE", "")
    if not branch or pr != "false":
        log("world: no manifest published: not a build of a branch")
        return
    if not key:
        log("world: no manifest published: no signing key (FLUFFY_WORLD_KEY_FILE)")
        return
    if not os.access(key, os.R_OK):
        fatal(f"world: can't read the signing key {key}")
    commit = git("rev-parse", "--verify", "HEAD").stdout.strip()
    # 40 digits: a world's tag names a SHA-1 commit (world.TAG).
    if not re.fullmatch(r"[0-9a-f]{40}", commit):
        fatal(f"world: {commit} is not a SHA-1 commit id")
    bc = os.environ.get("BUILDKITE_COMMIT", "")
    if re.fullmatch(r"[0-9a-f]{40,64}", bc) and bc != commit:
        fatal(f"world: the checkout is at {commit}, the build at {bc}")
    mode = the_plan["mode"]
    name, btag = world.commit_tag(commit, mode), world.branch_tag(branch, mode)
    if len(btag) > 128:
        fatal(f"world: branch {branch}'s tag would be longer than 128 characters")
    section("WORLD")
    publish_world(reg, name, key, packages, the_plan, commit, branch, native)
    if hold:
        log(f"world: {btag} not moved: held for the install test")
        return
    advance_branch(reg, btag, name, commit)


def publish_world(reg, name, key, packages, the_plan, commit, branch, native):
    """The world manifest of the plan's packages at commit, on branch,
    signed with key, checked against the trusted keys and pushed as name,
    unless name is published already; native, a native world's NATIVE_KEYS
    (pinned)."""
    mode, targets = the_plan["mode"], the_plan["targets"]
    if reg.digest(name):
        log(f"world: {name} is published already")
        return
    created = git("show", "-s", "--format=%cd", "--date=format-local:%Y-%m-%dT%H:%M:%SZ", commit,
                  env={**os.environ, "TZ": "UTC"})
    if created.returncode:
        fatal(f"world: no committer date for {commit}")
    created = created.stdout.strip()
    with tempfile.TemporaryDirectory() as d:
        f = os.path.join(d, "world.fstab")
        world.write(f, packages, commit, created, branch, mode, targets, native)
        if subprocess.run([world.signify(), "-S", "-s", key, "-m", f, "-x", f + ".sig"]).returncode:
            fatal(f"world: could not sign {name}")
        if world.verify(f, f + ".sig") is None:
            fatal(f"world: {name} is not signed by a trusted key ({' '.join(world.keys())})")
        log(f"world: {name} of {created}, {mode}, signed")
        if not reg.oras(["push", "--no-tty", "--artifact-type", "application/vnd.fluffy.world.v1",
                         "--annotation", f"org.opencontainers.image.revision={commit}",
                         "--annotation", f"org.opencontainers.image.created={created}",
                         "--annotation", f"vnd.fluffy.world.mode={mode}",
                         "--annotation", f"vnd.fluffy.world.branch={branch}",
                         "--annotation", f"vnd.fluffy.world.targets={' '.join(targets)}",
                         *(a for k in ("native-1", "cross") if native
                           for a in ("--annotation", f"vnd.fluffy.world.{k}={native[k]}")),
                         f"{reg.name}:{name}",
                         "world.fstab:application/vnd.fluffy.fstab",
                         "world.fstab.sig:application/vnd.fluffy.signify"], cwd=d):
            fatal(f"cache: could not publish {name}")
    log(f"world: published {name}, {len(packages)} images")


def advance_branch(reg, btag, name, commit):
    """The branch's tag btag moved to name, commit's world, unless btag's
    world is of commit already, or of a commit that commit doesn't descend
    from (one unknown here doesn't count: history rewritten)."""
    status, _, body = reg.get(f"manifests/{btag}", "application/vnd.oci.image.manifest.v1+json")
    if status not in (200, 404):
        fatal(f"cache: could not look up {btag} in {reg.name}")
    cur = ""
    if status == 200:
        rev = (json.loads(body).get("annotations") or {}).get("org.opencontainers.image.revision")
        cur = rev if isinstance(rev, str) and re.fullmatch(r"[0-9a-f]{40,64}", rev) else ""
    if cur == commit:
        log(f"world: {btag} is {name} already")
        return
    if cur and git("cat-file", "-e", f"{cur}^{{commit}}").returncode == 0 and \
            git("merge-base", "--is-ancestor", cur, commit).returncode != 0:
        log(f"world: {btag} stays at {cur[:12]}, which {commit} doesn't descend from")
        return
    if not reg.oras(["tag", f"{reg.name}:{name}", btag]):
        fatal(f"cache: could not tag {btag}")
    log(f"world: {btag} is now {name}" + (f" (was {cur[:12]})" if cur else ""))


def plan_rows(rows, the_plan):
    """The plan's packages, each with its row (fluffyci.fstab's line, its
    recipe and image checksums among it): the row of its package's image
    (its name carries the package), one each."""
    by_pkg = {}
    for row in fstab.lines(rows):
        if by_pkg.setdefault(row["package"], row) != row:
            fatal(f"promote: two rows of {row['package']}: {by_pkg[row['package']]['source']}, {row['source']}")
    packages = []
    for p in the_plan["packages"]:
        row = by_pkg.get(p["name"])
        if not row or not row["recipe"] or not row["image"]:
            fatal(f"promote: no row for {p['name']}")
        packages.append({"name": p["name"], "check": p["check"], **row})
    return packages


def main(args):
    hold = args[:1] == ["--hold"]
    if hold:
        args = args[1:]
    if len(args) < 3 or args[0] != "--rows":
        fatal(f"Usage: {sys.argv[0]} [--hold] --rows FILE [--native-1 FSTAB] [--cross FSTAB] <recipe>")
    rows = args[1]
    worlds, targets = plan.world_args(args[2:])
    if [os.path.basename(t) for t in targets] != ["world"]:
        fatal(f"promote: only a world is promoted, one recipe named world, not {' '.join(targets)}")
    if not os.path.isfile(rows):
        fatal(f"promote: no file {rows}")
    name = os.environ.get("FLUFFY_CACHE_REGISTRY")
    token_file = os.environ.get("FLUFFY_CACHE_TOKEN_FILE")
    if not name or not token_file or not os.access(token_file, os.R_OK):
        fatal("promote is for CI steps: it needs FLUFFY_CACHE_REGISTRY and a readable FLUFFY_CACHE_TOKEN_FILE")
    reg = registry.Registry(name, token_file, what="cache")
    section("PREPARE")
    the_plan = plan.load(targets, worlds=worlds)
    native = pinned(the_plan, worlds)
    packages = plan_rows(rows, the_plan)
    todo, n_vetted = [], 0
    for p in packages:
        vetted = reg.digest(registry.recipe_tag(p["recipe"]))
        if vetted:
            if vetted != p["image"]:
                fatal(f"promote: {p['recipe']} ({p['name']}) is vetted, but not as the image its row names")
            n_vetted += 1
            continue
        for tag in (registry.recipe_tag(p["recipe"], k) for k in ["built"] + (["checked"] if p["check"] else [])):
            d = reg.digest(tag)
            if not d:
                fatal(f"promote: {p['name']} has no {tag}")
            if d != p["image"]:
                fatal(f"promote: {tag} is not the image {p['name']}'s row names")
        todo.append(p)
    section("PUBLISH")
    if hold:
        log(f"promote: {len(todo)} images to vet once the install test passes, {n_vetted} vetted already, of {len(packages)}")
        todo = []
    for p in todo:
        # The .built version tagged as vetted (a tag never moves).
        if not reg.tag(registry.recipe_tag(p["recipe"], "built"), registry.recipe_tag(p["recipe"]), p["image"]):
            fatal(f"cache: could not promote {p['name']}")
    if not hold:
        log(f"promote: {len(todo)} images vetted, {n_vetted} were already, of {len(packages)}")
    publish(reg, packages, the_plan, native, hold)


if __name__ == "__main__":
    main(sys.argv[1:])
