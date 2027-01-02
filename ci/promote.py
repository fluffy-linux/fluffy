#!/usr/bin/env python3
"""ci/promote.py [--hold] --rows FILE [WORLDS] RECIPE: the last step of a
phase of a CI build (a machine's cross world, or a platform's native
one, on its machine's runners), after everything else in it passed: every image of the
plan of RECIPE (a recipe file's path, as swbuild takes it) is vetted, all
at once (a commit is all or nothing), then the world's manifest is
published.  RECIPE must be a world recipe (fluffyci.world.RECIPES:
cross-world, a machine's cross world; machine-world, its native one;
unkernel-world, Unkernel's), alone: a world's tags mean the whole world,
so nothing else is promoted.  The rows may be more than its plan's: its
plan's are taken.
WORLDS, natively:
--native-1 FSTAB --cross FSTAB, the build's pinned worlds (ci/worlds.py;
a seeded build's native-1 is its seed's), whose plan it is; or --tools
FSTAB, for a platform that no machine runs (fluffyci.world.FOR), the
world that built it.

--hold (a native world's, before its install test, which installs it by
its commit's tag): every image checked as for vetting, and the world's
manifest published as commit-<commit>.<platform> alone; nothing vetted,
the branch's tag not moved.  Nothing follows a commit's tag but that build's own
install test, so a world whose install test fails is never anyone's: the
same promote without --hold, once the install test has passed, vets it
and moves the branch's tag (its commit-<commit>.<platform> published
already).  So nothing of a phase of a build is vetted until all of that
phase's tests have passed (the user, 2026-12-06: no torn world;
ci/pipeline.py).

The rows (FILE: the world's every line, its packages' rows, see ci/step)
name each image: each package of the plan (swbuild plan) has the row
naming its image's file, read through libmount (fluffyci.fstab), whose
recipe checksum its build step's swbuild worked out.  Each image must be
published as <recipe-checksum>.built and, when its recipe has a CHECK,
.checked, with that very image; any that isn't stops the promotion before
anything is vetted.  Vetting tags the .built version <recipe-checksum>,
the tag local builds look up; images vetted already are left as they are
(a vetted tag never moves, and must be the row's image).  A part's image
(PARTS: the plan's part-of=) is tagged as its part's,
<recipe-checksum>-PART.built and <recipe-checksum>-PART, and has no
.checked: its recipe's own package's stands for the one build's CHECK.
A recipe's parts are vetted before its own package, so that its own
vetted tag, the last, says the whole recipe is (ci/gc.py).

The world manifest is the plan's fstab, written through libmount
(fluffyci.fstab), one row per package in plan order, after a header of
"# KEY VALUE" lines, its intro comment.  A native world leaves out the
build-only parts (world_rows: the user, 2026-12-13, "those are only for
lang pack aggregation and never make the final world manifest"): every
part that neither the targets nor a package kept NEEDS, and that no build
took from native-1, glibc-locales and each <pkg>-lang, which only lang's
build mounts.  They stay packages of the plan, vetted above, and the cache
keeps them by their recipe's row (ci/gc.py); the next native build takes
them from their recipes' builds.  A part that a build took from native-1
stays, though only builds mount it: the next build takes it there again,
and without it would start from the cross world every time (the seed: ci/step
plan).  And it leaves out a
-passN build, in whose place its final is: the WebAssembly world, built
once, breaks its one cycle so, as the cross build does its many (udev
builds with util-linux-pass1).  No row names that recipe, so the cache
keeps its image only while it is young; then it is built again.

  # fluffy-world 3
  # commit <the commit built, in full>
  # created <its committer date, ISO 8601 UTC: 2026-11-29T12:34:56Z>
  # branch <the branch it was built on>
  # mode cross            (or native)
  # targets machine-world
  /var/sw/acl-2.3.2.<sha256>.erofs /sw/acl erofs X-fluffy.needs="attr",X-fluffy.recipe-checksum=...,X-fluffy.size=... 0 0

A native world's header goes on with what its build was pinned to and
took from where (fluffyci.world.NATIVE_KEYS), from its plan's from=:

  # native-1 <its commit, or seed: this build's own seed>
  # cross <its commit>
  # from-native-1 MOUNT,...
  # from-here MOUNT,...
  # from-cross MOUNT,...

the mount points its builds took from native-1, from this build and from
cross (- for none).  From cross there is none in a world promoted, or it
is refused: a cross build proves that Fluffy can be built from any other
system, and starts the native builds, whose seed takes from it (ci/step
plan); nothing it made is in a world a system installs from, nor made
anything there (the user, 2026-12-24: "no cross packages or host packages
in the final works swctl gets for installing stuff").  A world of a
platform that no machine runs has one line in their place, the commit
whose world of its machine built it, every package of it:

  # tools <its commit>

A row's image's file name carries its sha256, its blob (format 2; format
1 had it in an X-fluffy.image-checksum option).  "created" is the
commit's committer date, not the promotion's: a commit's world always says
the same, and an old commit's world published late is still old, which is
what the installer's refusal of a world older than the installed one
needs.  It is signed with signify's format, by CI's sign step, and checked
against the trusted keys before it is published (the steps below), and
the two files are the
layers (application/vnd.fluffy.fstab, world.fstab; .signify,
world.fstab.sig) of an OCI artifact of type application/vnd.fluffy.world.v1,
whose annotations repeat the header (org.opencontainers.image.revision and
.created, vnd.fluffy.world.mode, .branch, .targets; a native world's
vnd.fluffy.world.native-1 and .cross), under two tags, its platform's
(PLATFORM: x86_64, the machine's, fluffyci.world.arch, or wasm64 for
Unkernel's worlds: fluffyci.world.platform; the header doesn't name it,
and needn't: its targets and every recipe checksum do):

  commit-<commit>.<PLATFORM>[.cross]  this commit's world; never moved
  <branch>.<PLATFORM>[.cross]         the branch's newest world; moved forward

The branch's name is the tags' as it is (the user, 2026-12-15:
"ghcr.io/fluffy-linux/sw:main"), so a branch CI builds is named
[a-z][a-z0-9]{0,31} (fluffyci.world.BRANCH; any other refused by the
plan step); commit- keeps a commit's tags apart from the cache's, bare
64-digit recipe checksums.  Only a
build of a branch publishes (BUILDKITE_BRANCH, not a pull request's), and
the branch's tag moves only to a descendant of the commit it names (or
from one this checkout doesn't have: history rewritten).

The signing key is never where this runs (the user, 2026-12-13: signing
on a Buildkite hosted agent, so that no GitHub runner is kept for it).
A world is published in three steps of CI's (ci/pipeline.py):
  promote --out DIR   the plan vetted (above), and its world, when it
                      isn't published yet, written unsigned to
                      DIR/world.fstab, with DIR/world.json, what its
                      publication needs (its name and tags, its
                      annotations, --hold); one published already only
                      has the branch's tag moved (not with --hold)
  sign                a hosted agent, with the key from a Buildkite secret
                      its queue alone may read: DIR/world.fstab.sig
                      (ci/sign-world)
  --publish DIR       the signature checked against the trusted keys, the
                      world pushed, and the branch's tag moved (not with
                      --hold)

ci/promote.py --join: the build's last step, once every architecture's
phases have passed (ci/step join): the commit's native worlds,
commit-<commit>.<PLATFORM> each, of every PLATFORM (fluffyci.world.PLATFORMS:
a world missing is fatal), joined as one OCI image index,
each manifest with its platform (linux/amd64, and Unkernel's linux/wasm:
PLATFORMS), as a multi-architecture container image is (the user, 2026-12-15: "All three
worlds converge into a single published multi-document manifest like a
docker multi arch one"), under the tags without a platform:

  commit-<commit>                  the index of this build's worlds
  <branch>                         the branch's newest index; moved forward

which a system follows (etc/sw/toushun.fstab.image), its swctl taking its
own platform's manifest from it, the kernel deciding (libfluffy's
fl_reg_manifest).  The
index is no more than its manifests, each signed: it names, and isn't
signed.  A later build of the same commit with other platforms (a
branch fast-forwarded to it) makes commit-<commit> again, of its own; the
branch's tag moves as a platform's does.  The same policy: only a
branch's build, and with every platform's world published.

A light world (fluffyci.world.LIGHT's recipes: light-world, a machine's;
unkernel-light-world, Unkernel's: NOTES, "Light: a small browser world
first, the full world behind it") is native, as the full ones are.  It
is promoted as --hold promotes, whatever the flags, but without its
checks (the light lane runs none; the full build behind it runs them
all: the user, 2026-12-19, "The unchecked packages would simply be the
cost of getting it out sooner to try"): every image .built and its row's,
nothing vetted, ever, and its world published as
commit-<commit>.<platform>.light alone, for the light lane's tests.

ci/promote.py --join --light: the light lane's last step, once every
platform's light world is published and tested: the index of the
commit's light worlds, commit-<commit>.light, as --join makes the
native one's, and the branch's light tags, <branch>.light and each
<branch>.<platform>.light, moved to this commit's (the user, 2026-12-20:
"All three pass, publish light manifest that try.libfluffy.so/light can
grab from a swctl upgrade").  Nothing of main's: a light world is never
anyone's main.

Environment: FLUFFY_CACHE_REGISTRY; FLUFFY_CACHE_TOKEN_FILE; CROSS, as for
the build; BUILDKITE_BRANCH, BUILDKITE_COMMIT, BUILDKITE_PULL_REQUEST;
FLUFFY_CI_SEEDED=1 in a seeded native build, whose
native-1 is its own seed (ci/step).
"""
import concurrent.futures
import hashlib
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
# The end of a -passN build's name (libfluffy's fl_pass_suffix).
PASS = re.compile(r"-pass[0-9]+$")


def git(*args, env=None):
    return subprocess.run(["git", "-c", f"safe.directory={REPO}", *args], cwd=REPO, env=env,
                          stdout=subprocess.PIPE, stderr=subprocess.DEVNULL, text=True)


def pinned(the_plan, worlds):
    """A native plan's NATIVE_KEYS (fluffyci.world.write's native):
    the pinned worlds' commits, their signed headers read again, and the
    mount points its builds took from each (from=); None for cross."""
    if the_plan["mode"] != "native":
        return None
    files = dict(zip(worlds[::2], worlds[1::2]))
    if "--tools" in files:
        # Built for a platform no machine runs: the world whose tools did.
        f = files["--tools"]
        head = world.verify(f, f + ".sig")
        if head is None:
            fatal(f"promote: {f} is not a world manifest signed by a trusted key")
        return {"tools": head["commit"]}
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


def branch_build():
    """(the branch, the commit checked out) of a build of a branch (not a
    pull request's), the build's commit; None for any other build."""
    branch, pr = os.environ.get("BUILDKITE_BRANCH", ""), os.environ.get("BUILDKITE_PULL_REQUEST", "false")
    if not branch or pr != "false":
        return None
    commit = git("rev-parse", "--verify", "HEAD").stdout.strip()
    # 40 digits: a world's tag names a SHA-1 commit (world.TAG).
    if not re.fullmatch(r"[0-9a-f]{40}", commit):
        fatal(f"world: {commit} is not a SHA-1 commit id")
    bc = os.environ.get("BUILDKITE_COMMIT", "")
    if re.fullmatch(r"[0-9a-f]{40,64}", bc) and bc != commit:
        fatal(f"world: the checkout is at {commit}, the build at {bc}")
    # (Its name, its tags': world.BRANCH, or fatal.)
    world.branch_tag(branch, "native")
    return branch, commit


def publish(reg, packages, the_plan, native, hold, out):
    """The publish policy (see the module's doc), for a build of a branch,
    of the commit checked out: the vetted plan's world, unless it is
    published already, written unsigned to out for the sign step
    (world.fstab, and world.json for --publish); one published already
    has the branch's tag moved to it (not with hold).  native, a native
    world's NATIVE_KEYS (pinned)."""
    os.makedirs(out, exist_ok=True)
    nothing = {"publish": False}
    built = branch_build()
    if not built:
        log("world: no manifest published: not a build of a branch")
        write_json(os.path.join(out, "world.json"), nothing)
        return
    branch, commit = built
    mode, targets = the_plan["mode"], the_plan["targets"]
    platform = world.platform(targets[0])
    tmode = "light" if world.light(targets[0]) else mode
    name, btag = world.commit_tag(commit, tmode, platform), world.branch_tag(branch, tmode, platform)
    section("WORLD")
    if reg.digest(name):
        log(f"world: {name} is published already")
        write_json(os.path.join(out, "world.json"), nothing)
        if hold:
            log(f"world: {btag} not moved: held until the tests have passed")
            return
        advance_branch(reg, btag, name, commit)
        return
    created = git("show", "-s", "--format=%cd", "--date=format-local:%Y-%m-%dT%H:%M:%SZ", commit,
                  env={**os.environ, "TZ": "UTC"})
    if created.returncode:
        fatal(f"world: no committer date for {commit}")
    created = created.stdout.strip()
    if mode == "native":
        mounted = (native or {}).get("from-native-1", "-")
        rows = world_rows(packages, targets, [] if mounted == "-" else mounted.split(","))
    else:
        rows = packages
    world.write(os.path.join(out, "world.fstab"), rows, commit, created, branch, mode, targets, native)
    write_json(os.path.join(out, "world.json"),
               {"publish": True, "name": name, "btag": btag, "commit": commit, "created": created,
                "mode": mode, "branch": branch, "targets": targets, "native": native or {},
                "hold": hold, "images": len(rows)})
    log(f"world: {name} of {created}, {mode}, {len(rows)} rows ({len(packages) - len(rows)} build-only ones "
        f"left out), written for the sign step ({out})")


def world_rows(packages, targets, mounted):
    """A native world's rows: packages (plan_rows), in order, but what is
    only built with: a -passN build, and a part that neither targets nor
    any package kept NEEDS (the rows' X-fluffy.needs), nor one of mounted,
    what the builds took from native-1.  Every recipe's own
    package stays, NEEDed or not, and with it what it NEEDS, a -passN as
    its final: so the manifest is closed under NEEDS, as a system installs
    it (llvm, in Unkernel's light world only to build the kernel, brings
    its part llvm-lib).  But one that nobody NEEDS, and that NEEDS what
    this plan doesn't build, is left out, and said: a recipe's default
    set, where only one of its parts was wanted (gzip, for gzip-core: its
    scripts NEED less).  A mirror of common.sh's needs_closure -f (NOTES,
    "One closure, in common.sh")."""
    packages = [p for p in packages if not PASS.search(p["name"])]
    by = {p["name"]: p for p in packages}

    def close(roots):
        """What roots NEED, themselves with it; and a name that has no row (or None)."""
        closure, todo = set(), list(roots)
        while todo:
            n = PASS.sub("", todo.pop())
            if n in closure:
                continue
            if n not in by:
                return closure, n
            closure.add(n)
            todo.extend(by[n]["needs"])
        return closure, None

    closure, missing = close([*targets, *mounted])
    if missing:
        fatal(f"promote: the plan's packages NEED {missing}, which has no row")
    for p in packages:
        if p["part"] is None and p["name"] not in closure:
            own, missing = close([p["name"]])
            if missing:
                log(f"promote: {p['name']} is left out: it NEEDS {missing}, which this plan doesn't build")
            else:
                closure |= own
    return [p for p in packages if p["name"] in closure]


def write_json(path, value):
    with open(path, "w") as f:
        json.dump(value, f)


def publish_signed(reg, d):
    """--publish d: the world promote --out wrote to d, which the sign step
    signed (d/world.fstab.sig), checked against the trusted keys and pushed
    as its name, unless it is published already; then the branch's tag
    moved to it (not with --hold)."""
    f = os.path.join(d, "world.fstab")
    with open(os.path.join(d, "world.json")) as j:
        w = json.load(j)
    if not w["publish"]:
        log("world: nothing to publish: promote had none to (published already, or not a branch's build)")
        return
    name = w["name"]
    section("WORLD")
    if reg.digest(name):
        log(f"world: {name} is published already")
    else:
        if not os.path.isfile(f + ".sig"):
            fatal(f"world: {name} has no signature ({f}.sig): the sign step made none")
        if world.verify(f, f + ".sig") is None:
            fatal(f"world: {name} is not signed by a trusted key ({' '.join(world.keys())})")
        log(f"world: {name} of {w['created']}, {w['mode']}, signed")
        native = w["native"]
        if not reg.oras(["push", "--no-tty", "--artifact-type", "application/vnd.fluffy.world.v1",
                         "--annotation", f"org.opencontainers.image.revision={w['commit']}",
                         "--annotation", f"org.opencontainers.image.created={w['created']}",
                         "--annotation", f"vnd.fluffy.world.mode={w['mode']}",
                         "--annotation", f"vnd.fluffy.world.branch={w['branch']}",
                         "--annotation", f"vnd.fluffy.world.targets={' '.join(w['targets'])}",
                         *(a for k in ("native-1", "cross", "tools") if k in native
                           for a in ("--annotation", f"vnd.fluffy.world.{k}={native[k]}")),
                         f"{reg.name}:{name}",
                         "world.fstab:application/vnd.fluffy.fstab",
                         "world.fstab.sig:application/vnd.fluffy.signify"], cwd=d):
            fatal(f"cache: could not publish {name}")
        log(f"world: published {name}, {w['images']} images")
    if w["hold"]:
        log(f"world: {w['btag']} not moved: held until the tests have passed")
        return
    advance_branch(reg, w["btag"], name, w["commit"])


def advance_branch(reg, btag, name, commit):
    """The branch's tag btag moved to name, commit's world (or the index
    of its worlds), unless btag's is of commit already, or of a commit
    that commit doesn't descend from (one unknown here doesn't count:
    history rewritten)."""
    status, _, body = reg.get(f"manifests/{btag}", registry.MANIFEST_TYPES)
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


def join(reg, light):
    """--join [--light] (see the module's doc): commit-<commit>, the index
    of the commit's native worlds of every platform, each
    commit-<commit>.<platform>, and the branch's tag moved to it; light,
    of its light worlds (.light), and the branch's light tags too, the
    index's and each platform's."""
    platforms = list(world.LIGHT if light else world.PLATFORMS)
    tmode = "light" if light else "native"
    built = branch_build()
    if not built:
        log("world: nothing joined: not a build of a branch")
        return
    branch, commit = built
    entries, created = [], None
    for p in platforms:
        tag = world.commit_tag(commit, tmode, p)
        status, _, body = reg.get(f"manifests/{tag}", "application/vnd.oci.image.manifest.v1+json")
        if status != 200:
            fatal(f"world: no {tag} to join (HTTP {status})")
        m = json.loads(body)
        ann = m.get("annotations") or {}
        if m.get("artifactType") != "application/vnd.fluffy.world.v1" or \
                ann.get("org.opencontainers.image.revision") != commit or ann.get("vnd.fluffy.world.mode") != "native":
            fatal(f"world: {tag} is not {commit[:12]}'s {'light' if light else 'native'} world")
        created = created or ann.get("org.opencontainers.image.created")
        # The manifest's very bytes' digest and size, as the index names it.
        platform = world.PLATFORMS[p][2]
        entries.append({"mediaType": "application/vnd.oci.image.manifest.v1+json",
                        "digest": "sha256:" + hashlib.sha256(body).hexdigest(), "size": len(body),
                        "platform": dict(platform)})
        log(f"world: {tag} is {platform['os']}/{platform['architecture']}'s, "
            f"{entries[-1]['digest']}")
    index = {"schemaVersion": 2, "mediaType": "application/vnd.oci.image.index.v1+json",
             "artifactType": "application/vnd.fluffy.world.v1", "manifests": entries,
             "annotations": {"org.opencontainers.image.revision": commit,
                             "org.opencontainers.image.created": created,
                             "vnd.fluffy.world.mode": tmode, "vnd.fluffy.world.branch": branch}}
    name, btag = world.commit_tag(commit, tmode), world.branch_tag(branch, tmode)
    section("JOIN")
    status, _, body = reg.get(f"manifests/{name}", "application/vnd.oci.image.index.v1+json")
    if status == 200 and [e.get("digest") for e in json.loads(body).get("manifests") or []] == \
            [e["digest"] for e in entries]:
        log(f"world: {name} joins these worlds already")
    else:
        with tempfile.TemporaryDirectory() as d:
            f = os.path.join(d, "index.json")
            with open(f, "w") as out:
                json.dump(index, out, separators=(",", ":"))
            if not reg.oras(["manifest", "push", "--media-type", "application/vnd.oci.image.index.v1+json",
                             f"{reg.name}:{name}", f]):
                fatal(f"cache: could not publish {name}")
        log(f"world: published {name}, the index of {' '.join(platforms)}")
    if light:
        # Each platform's light world, held by its promote until now.
        for p in platforms:
            advance_branch(reg, world.branch_tag(branch, "light", p), world.commit_tag(commit, "light", p), commit)
    advance_branch(reg, btag, name, commit)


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
        # (A world's every line gives its image's size, swctl's meter's.)
        if row["size"] is None:
            fatal(f"promote: {p['name']}'s row has no X-fluffy.size: {row['source']}")
        # A part's own name in its recipe's (part-of=: foo's foo-doc, doc).
        part = p["name"][len(p["part-of"]) + 1:] if "part-of" in p else None
        packages.append({"name": p["name"], "check": p["check"], "part": part, **row})
    return packages


def registry_of():
    """The cache's registry, with its token: promote is CI's."""
    name = os.environ.get("FLUFFY_CACHE_REGISTRY")
    token_file = os.environ.get("FLUFFY_CACHE_TOKEN_FILE")
    if not name or not token_file or not os.access(token_file, os.R_OK):
        fatal("promote is for CI steps: it needs FLUFFY_CACHE_REGISTRY and a readable FLUFFY_CACHE_TOKEN_FILE")
    return registry.Registry(name, token_file, what="cache")


def main(args):
    if args[:1] == ["--join"]:
        if args[1:] not in ([], ["--light"]):
            fatal(f"Usage: {sys.argv[0]} --join [--light] (every platform's: {' '.join(world.PLATFORMS)})")
        join(registry_of(), args[1:] == ["--light"])
        return
    if args[:1] == ["--publish"]:
        if len(args) != 2:
            fatal(f"Usage: {sys.argv[0]} --publish DIR")
        publish_signed(registry_of(), args[1])
        return
    hold = args[:1] == ["--hold"]
    if hold:
        args = args[1:]
    if len(args) < 5 or args[0] != "--out" or args[2] != "--rows":
        fatal(f"Usage: {sys.argv[0]} [--hold] --out DIR --rows FILE [--native-1 FSTAB] [--cross FSTAB] <recipe>")
    out, rows = args[1], args[3]
    worlds, targets = plan.world_args(args[4:])
    if len(targets) != 1 or os.path.basename(targets[0]) not in world.RECIPES:
        fatal(f"promote: only a world is promoted, one recipe named {' or '.join(world.RECIPES)}, not {' '.join(targets)}")
    if not os.path.isfile(rows):
        fatal(f"promote: no file {rows}")
    # A light world: held, whatever the flags, and unchecked (above).
    light = world.light(os.path.basename(targets[0]))
    hold = hold or light
    reg = registry_of()
    section("PREPARE")
    the_plan = plan.load(targets, worlds=worlds)
    native = pinned(the_plan, worlds)
    if native and native.get("from-cross", "-") != "-":
        fatal(f"promote: a native world is built with nothing from the cross world, but this one took {native['from-cross']}")
    packages = plan_rows(rows, the_plan)
    todo, n_vetted = [], 0
    # The vetted tags looked up 8 at once (a world's packages: lang's 200 and
    # more packs among them).
    with concurrent.futures.ThreadPoolExecutor(8) as pool:
        vetted_of = list(pool.map(lambda p: reg.digest(registry.recipe_tag(p["recipe"], part=p["part"])), packages))
    for p, vetted in zip(packages, vetted_of):
        if vetted:
            if vetted != p["image"]:
                fatal(f"promote: {registry.recipe_tag(p['recipe'], part=p['part'])} ({p['name']}) is vetted, "
                      "but not as the image its row names")
            n_vetted += 1
            continue
        for tag in (registry.recipe_tag(p["recipe"], k, p["part"])
                    for k in ["built"] + (["checked"] if p["check"] and not light else [])):
            d = reg.digest(tag)
            if not d:
                fatal(f"promote: {p['name']} has no {tag}")
            if d != p["image"]:
                fatal(f"promote: {tag} is not the image {p['name']}'s row names")
        todo.append(p)
    section("PUBLISH")
    if light:
        log(f"promote: a light world: {len(todo)} images unchecked and left unvetted, {n_vetted} vetted already, "
            f"of {len(packages)}")
        todo = []
    elif hold:
        log(f"promote: {len(todo)} images to vet once the install test passes, {n_vetted} vetted already, of {len(packages)}")
        todo = []
    # The .built version tagged as vetted (a tag never moves), 8 at once:
    # every part first, then the recipes' own packages, so that a recipe's
    # own vetted tag, its last, stands for its parts too.
    def vet(p):
        if not reg.tag(registry.recipe_tag(p["recipe"], "built", p["part"]), registry.recipe_tag(p["recipe"], part=p["part"]),
                       p["image"]):
            fatal(f"cache: could not promote {p['name']}")
    with concurrent.futures.ThreadPoolExecutor(8) as pool:
        list(pool.map(vet, [p for p in todo if p["part"] is not None]))
        list(pool.map(vet, [p for p in todo if p["part"] is None]))
    if not hold:
        log(f"promote: {len(todo)} images vetted, {n_vetted} were already, of {len(packages)}")
    publish(reg, packages, the_plan, native, hold, out)


if __name__ == "__main__":
    main(sys.argv[1:])
