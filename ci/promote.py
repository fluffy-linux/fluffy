#!/usr/bin/env python3
"""ci/promote.py [--check] --rows DIR RECIPE...: the last step of a CI
build, after every check step and the boot test passed: every image of
the plan of RECIPEs (recipe files' paths, as swctl takes them) is
vetted, all at once (a commit is all or nothing), then the world's
manifest is published.

The rows (DIR/in: the targets' build steps' rows, see ci/pipeline.py)
name each image: written as an fstab of its own, swctl status checks
each line is its package's recipe's (its recipe checksum the one worked
out).  Each image
must be published as <pkg>.<recipe-checksum>.built and, when its recipe
has a CHECK, .checked, with that very image; any that isn't stops the
promotion before anything is vetted.  Vetting tags the .built version
<pkg>.<recipe-checksum>, the tag local builds look up; images vetted
already are left as they are (a vetted tag never moves, and must be the
row's image).  --check: everything up to vetting, nothing vetted or
published.

The world manifest is the plan's fstab, one row per package in plan order,
after a header of "# KEY VALUE" lines:

  # fluffy-world 1
  # commit <the commit built, in full>
  # created <its committer date, ISO 8601 UTC: 2026-11-29T12:34:56Z>
  # branch <the branch it was built on>
  # mode cross            (or native)
  # targets world
  /sw/acl-2.3.2.squashfs /sw/acl squashfs X-fluffy.image-checksum=...,X-fluffy.needs="attr",X-fluffy.recipe-checksum=... 0 0

A row's X-fluffy.image-checksum is its image's blob.  "created" is the
commit's committer date, not the promotion's: a commit's world always says
the same, and an old commit's world published late is still old, which is
what the installer's refusal of a world older than the installed one
needs.  It is signed with signify (FLUFFY_WORLD_KEY_FILE; checked against
the trusted keys before it is published), and the two files are the
layers (application/vnd.fluffy.fstab, world.fstab; .signify,
world.fstab.sig) of an OCI artifact of type application/vnd.fluffy.world.v1,
whose annotations repeat the header (org.opencontainers.image.revision and
.created, vnd.fluffy.world.mode, .branch, .targets), under two tags:

  world.<commit>[.cross]           this commit's world; never moved
  world.branch-<hex>[.cross]       the branch's newest world; moved forward

The branch's name is written as the hex of its UTF-8 bytes (OCI tags are
[A-Za-z0-9_][A-Za-z0-9._-]{0,127}): 🐶's native world is
world.branch-f09f90b6, its cross world world.branch-f09f90b6.cross.  Only a
build of a branch publishes (BUILDKITE_BRANCH, not a pull request's), only
with a signing key, and the branch's tag moves only to a descendant of the
commit it names (or from one this checkout doesn't have: history
rewritten).

Environment: FLUFFY_CACHE_REGISTRY; FLUFFY_CACHE_TOKEN_FILE (not for
--check); CROSS, as for the build; BUILDKITE_BRANCH, BUILDKITE_COMMIT,
BUILDKITE_PULL_REQUEST; FLUFFY_WORLD_KEY_FILE.
"""
import os
import re
import subprocess
import sys
import tempfile

sys.dont_write_bytecode = True
sys.path.insert(0, os.path.dirname(os.path.realpath(__file__)))
import fluffyci  # noqa: E402
from fluffyci import fatal, log, section  # noqa: E402
from fluffyci import plan, registry, world  # noqa: E402

REPO = fluffyci.REPO


def tag(p, suffix=None):
    """A recipe's tag: <pkg>.<recipe-checksum>[.SUFFIX], + as _."""
    return f"{p['name'].replace('+', '_')}.{p['recipe']}" + (f".{suffix}" if suffix else "")


def git(*args):
    return subprocess.run(["git", "-c", f"safe.directory={REPO}", *args], cwd=REPO,
                          stdout=subprocess.PIPE, stderr=subprocess.DEVNULL, text=True)


def world_manifest(packages, commit, created, branch, mode, targets):
    return "".join([
        "# fluffy-world 1\n", f"# commit {commit}\n", f"# created {created}\n", f"# branch {branch}\n",
        f"# mode {mode}\n", f"# targets {' '.join(targets)}\n", *(p["row"] + "\n" for p in packages)])


def publish_world(reg, token_file, packages, targets):
    """Publish the vetted plan's world manifest, and move the branch's tag
    to it (see the module's doc)."""
    branch, pr = os.environ.get("BUILDKITE_BRANCH", ""), os.environ.get("BUILDKITE_PULL_REQUEST", "false")
    mode = "cross" if "CROSS" in os.environ else "native"
    suffix = ".cross" if mode == "cross" else ""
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
    # 40 digits: a 64-digit commit's world.<commit> would look like a
    # package's tag.
    if not re.fullmatch(r"[0-9a-f]{40}", commit):
        fatal(f"world: {commit} is not a SHA-1 commit id")
    bc = os.environ.get("BUILDKITE_COMMIT", "")
    if re.fullmatch(r"[0-9a-f]{40,64}", bc) and bc != commit:
        fatal(f"world: the checkout is at {commit}, the build at {bc}")
    name, btag = f"world.{commit}{suffix}", world.branch_tag(branch, mode)
    if len(btag) > 128:
        fatal(f"world: branch {branch}'s tag would be longer than 128 characters")
    section("WORLD")
    if registry.image_digest(reg, name):
        log(f"world: {name} is published already")
    else:
        created = subprocess.run(["git", "-c", f"safe.directory={REPO}", "show", "-s", "--format=%cd",
                                  "--date=format-local:%Y-%m-%dT%H:%M:%SZ", commit], cwd=REPO,
                                 env={**os.environ, "TZ": "UTC"}, stdout=subprocess.PIPE, text=True)
        if created.returncode:
            fatal(f"world: no committer date for {commit}")
        created = created.stdout.strip()
        with tempfile.TemporaryDirectory() as d:
            f = os.path.join(d, "world.fstab")
            with open(f, "w", encoding="utf-8") as fh:
                fh.write(world_manifest(packages, commit, created, branch, mode, targets))
            if subprocess.run([world.signify(), "-S", "-s", key, "-m", f, "-x", f + ".sig"]).returncode:
                fatal(f"world: could not sign {name}")
            if world.verify(f, f + ".sig") is None:
                fatal(f"world: {name} is not signed by a trusted key ({' '.join(world.keys())})")
            log(f"world: {name} of {created}, {mode}, signed")
            if not registry.oras(["push", "--no-tty", "--artifact-type", "application/vnd.fluffy.world.v1",
                                  "--annotation", f"org.opencontainers.image.revision={commit}",
                                  "--annotation", f"org.opencontainers.image.created={created}",
                                  "--annotation", f"vnd.fluffy.world.mode={mode}",
                                  "--annotation", f"vnd.fluffy.world.branch={branch}",
                                  "--annotation", f"vnd.fluffy.world.targets={' '.join(targets)}",
                                  f"{reg.host}/{reg.repo}:{name}",
                                  "world.fstab:application/vnd.fluffy.fstab",
                                  "world.fstab.sig:application/vnd.fluffy.signify"], token_file, cwd=d):
                fatal(f"cache: could not publish {name}")
        log(f"world: published {name}, {len(packages)} images")
    status, _, body = reg.get(f"manifests/{btag}", "application/vnd.oci.image.manifest.v1+json")
    if status not in (200, 404):
        fatal(f"cache: could not look up {btag} in {reg.host}/{reg.repo}")
    cur = ""
    if status == 200:
        m = re.search(r'"org\.opencontainers\.image\.revision":"([0-9a-f]{40,64})"', body.decode())
        cur = m.group(1) if m else ""
    if cur == commit:
        log(f"world: {btag} is {name} already")
        return
    if cur and git("cat-file", "-e", f"{cur}^{{commit}}").returncode == 0 and \
            git("merge-base", "--is-ancestor", cur, commit).returncode != 0:
        log(f"world: {btag} stays at {cur[:12]}, which {commit} doesn't descend from")
        return
    if not registry.oras(["tag", f"{reg.host}/{reg.repo}:{name}", btag], token_file):
        fatal(f"cache: could not tag {btag}")
    log(f"world: {btag} is now {name}" + (f" (was {cur[:12]})" if cur else ""))


def plan_rows(rows, targets):
    """The targets' plan, each package with its recipe and image checksums
    and its line (row), from the rows, written as an fstab (FSTAB) for
    swctl status, which only counts a line that is its recipe's."""
    with tempfile.TemporaryDirectory() as d:
        fstab = os.path.join(d, "fstab")
        plan.write_fstab(fstab, plan.rows(os.path.join(rows, "in")))
        packages = plan.status(targets, fstab)
    for p in packages:
        if p["state"] != "line":
            fatal(f"promote: no row for {p['name']}, of its recipe")
        p["row"] = p["line"]
    return packages


def main(args):
    check_only = args[:1] == ["--check"]
    args = args[1:] if check_only else args
    if len(args) < 3 or args[0] != "--rows":
        fatal(f"Usage: {sys.argv[0]} [--check] --rows DIR <recipe...>")
    rows, targets = args[1], args[2:]
    if not os.path.isdir(rows):
        fatal(f"promote: no directory {rows}")
    name = os.environ.get("FLUFFY_CACHE_REGISTRY")
    token_file = os.environ.get("FLUFFY_CACHE_TOKEN_FILE")
    if not name or not check_only and not (token_file and os.access(token_file, os.R_OK)):
        fatal("promote is for CI steps: it needs FLUFFY_CACHE_REGISTRY and a readable FLUFFY_CACHE_TOKEN_FILE")
    reg = registry.Registry(name, registry.read_token(token_file) if token_file else None, what="cache")
    section("PREPARE")
    packages = plan_rows(rows, targets)
    todo, n_vetted = [], 0
    for p in packages:
        vetted = registry.image_digest(reg, tag(p))
        if vetted:
            if vetted != p["image"]:
                fatal(f"promote: {tag(p)} is vetted, but not as the image {p['name']}'s row names")
            n_vetted += 1
            continue
        for suffix in ["built"] + (["checked"] if p["check"] else []):
            d = registry.image_digest(reg, tag(p, suffix))
            if not d:
                fatal(f"promote: {p['name']} has no {tag(p, suffix)}")
            if d != p["image"]:
                fatal(f"promote: {tag(p, suffix)} is not the image {p['name']}'s row names")
        todo.append(p)
    if check_only:
        log(f"promote --check: {len(todo)} images to vet, {n_vetted} vetted already, of {len(packages)}")
        return
    section("PUBLISH")
    for p in todo:
        # Tag the .built version as vetted, unless that tag exists already.
        if not registry.image_digest(reg, tag(p)) and \
                not registry.oras(["tag", f"{name}:{tag(p, 'built')}", tag(p)], token_file):
            fatal(f"cache: could not promote {p['name']}")
    log(f"promote: {len(todo)} images vetted, {n_vetted} were already, of {len(packages)}")
    # The manifest names its targets by their packages' names.
    publish_world(reg, token_file, packages, [os.path.basename(t) for t in targets])


if __name__ == "__main__":
    main(sys.argv[1:])
