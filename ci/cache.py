#!/usr/bin/env python3
"""ci/cache.py build|check|checked|converge [WORLDS] RECIPE: a CI build step's or check
step's dealings with the binary cache for PKG, the package of RECIPE (a
recipe file's path, as swbuild takes it), around swbuild, which builds and
checks and only ever reads the cache.  WORLDS, natively: --native-1
FSTAB (not at bootstrap) --cross FSTAB, the build's pinned worlds
(ci/worlds.py), passed on to swbuild, which takes every mount from them
but those built by this build's steps (their rows).  ci/cache.py
unsettled|converged ...: what ci/step's plan and converge steps ask of
it (below).

The cache's tags are named by recipe checksums alone (see NOTES, "The
cache's tags by recipe checksum").  CI's own (a commit is all or
nothing): a build step publishes its image as <recipe>.built, which every
later CI step, in any build, uses (the image is its recipe's output;
whether it is tested is another tag), and its deferred check's tree as
<recipe>.tree; a check step whose tests pass tags the same image
<recipe>.checked, so a later build doesn't run them again.  Only the
build's promote step (ci/promote.py), after every check and the boot test
passed, tags the whole plan vetted, <recipe>: the only tag local builds,
and anyone else, ask for.  A tag, once there, never moves: right before a
push or a tag, ci/ looks the tag up, and pushes nothing when it is there
as the same image, and stops when it is there as another
(Registry.there); but a .tree there already is kept whatever it holds,
since a tree isn't reproducible.

A recipe with PARTS makes more packages than PKG from its one build,
PKG-PART for each part: its packages, a set (own), published, cached and
compared as one; each image has its own tags (<recipe>-PART,
<recipe>-PART.built: registry.recipe_tag), while the tree and .checked are
PKG's alone (one build, one CHECK).  A recipe is cached when every one of
its images is, all vetted or all .built: one missing builds them all.

The root's fstab is the step's rows (a build step's: the lines of every
package of PKG's plan but PKG's own; a check step's: those and PKG's own),
whole, as ci/step wrote them: swbuild then finds each
package by its line (one that is its recipe's), and fetches what PKG's
build mounts.  The fstab is replaced, not merged: what the step was
given is all it builds with, and a line an earlier step on the same
agent left would count only if it were its recipe's anyway; the images
stay, and one already here (its xattr checked) isn't downloaded again.
PKG (the recipe file's name) has the line naming its image's file, read
through libmount (fluffyci.fstab): swbuild writes every line.

build: swbuild build --defer-check --resolve-unvetted, which takes a
.built image too: when the cache has PKG's image, vetted or .built
(any earlier CI build's, or a retried step's), swbuild writes its line
without fetching it; otherwise it builds it with CHECK deferred, and the
tree and image are published.  The root's fstab then holds the rows
given and PKG's line, which ci/step stores as PKG's row.

check [PIECE]: once PKG's image is vetted or .checked, nothing.  Otherwise its
CHECK runs on the published tree (swbuild check), against the images PKG was
built against, tested or not, and when it passes the image is tagged
.checked.  A retried check fetches the tree again; nothing is rebuilt but
a .built image with no tree, which is built again for its tree (the same
image, or fatal).
With PIECE, one piece of PKG's CHECKS (swbuild check RECIPE PIECE), which
tags nothing.

checked: for a package with CHECKS, once every piece passed (the
pipeline's check-<pkg> waits for them): its image tagged .checked.

converge (natively): round 2 of a native world (round 3 with
FLUFFY_CI_ROUND=3), PKG built as build builds it, with WORLDS' --round-1
the round before's world (swbuild's native-1, this build's own: round 1's,
its native rows, every package's line; or round 2's: ci/step world_rows)
and the root's fstab the same rows, so that every mount is that round's
image, the build tool's too.  Converged: PKG's images are the ones its
lines there name.  Inputs that came out of the round before as they went
in give its recipe checksum there, nothing built; others give another,
whose images are built (or cached) and published as build publishes them.
Another image: in round 2, published all the same, round 3 to decide
(ci/step converged: round 2's world takes it, and round 3 must give it
again); in round 3, the step fails, the image kept as its artifact
(converge/, as verify/), a world that hasn't reached its fixed point by
round 3 being a failed build (the user, 2026-12-06:
"converge failure = build failure"; 2026-12-14, "Round 3 iff round 2
didn't converge").

unsettled PLAN FSTAB PKG...: the plan step's: of PKGs, those with a CHECK or
CHECKS (by PLAN, swbuild plan's records in a file) whose image, by their
lines in FSTAB, is neither vetted nor .checked (settled, as check steps
ask), printed a line each: their checks are still to run.  Read
anonymously, with no memo (it runs as the agent's user, at times with no
root), all at once.

converged PLAN BEFORE AFTER PKG...: the converge build's converge and
converged steps': each PKG whose image of this round (2, or 3 with
FLUFFY_CI_ROUND=3) is cached (its line in AFTER, swbuild resolve's)
checked against its line in BEFORE, the round before's world: the same
image, converged; another, in round 2, every package of its recipe (by
PLAN: PARTS, a recipe's packages a set) printed a line each, for round 2's
world to take its round-2 lines; in round 3, NOT CONVERGED, fatal once all
are checked.

Tags found are remembered for the build in the store's cache-seen
(work/sw), one line "TAG DIGEST" each, swbuild's too (the build step's
target found in the cache is not asked for again): while a vetted or
.built tag is there it names the same image, and every image fetched is
checked against its digest anyway.  ci/step removes the memo at the
agent's first build or check step of another build: between builds, gc
may delete a tag it names.  The file is read only if it is root's
and no one else can write it (a planted .checked tag would skip a
package's tests), and a line that doesn't match is skipped.

The compile cache (see NOTES, "A compile cache beside each package's
image"): a build step builds with FLUFFY_CCACHE set, its package's cache,
swbuild's work/ccache/PKG, taken first from its previous image: PKG's
row in the branch's last world of the build's mode (natively native-1;
cross, the branch's cross world, <branch>.<platform>.cross; a light
build, FLUFFY_CI_LIGHT, the branch's light world of its platform alone,
<branch>.<platform>.light), whose
vetted manifest carries it as a second layer
(application/vnd.fluffy.ccache.v1.tar+zstd) beside the image; none
there, an empty cache.  The cache this build leaves is pushed as the
same layer of its .built manifest.  Nothing else reads it: an image is
its manifest's first layer everywhere (Registry.digest, libfluffy), and
the cache is never compared.  A verify build takes none, which proves
that the cache changed no image.

A verify build's build step (FLUFFY_VERIFY=1; see ci/pipeline.py)
publishes nothing: swbuild builds PKG again even when its image is cached
(swbuild build --rebuild), and the image is compared with the one PKG's
vetted tag names.  The same:
REPRODUCED.  Another: the step fails, the image built kept as its artifact
(verify/, in the checkout, the agent's user's) for its files to be
compared with the vetted image's.

Environment: FLUFFY, CROSS, FLUFFY_VERIFY, FLUFFY_CI_ROUND (converge,
converged), FLUFFY_CI_LIGHT; BUILDKITE_BRANCH (the compile cache's
branch worlds);
FLUFFY_CACHE_REGISTRY and a
readable FLUFFY_CACHE_TOKEN_FILE.  Run as root; unsettled and converged
as anyone, with no token.
"""
import concurrent.futures
import json
import os
import re
import shutil
import stat
import subprocess
import sys
import time

sys.dont_write_bytecode = True
sys.path.insert(0, os.path.dirname(os.path.realpath(__file__)))
from fluffyci import fatal, log, section  # noqa: E402
from fluffyci import REPO, fstab, plan, registry, world  # noqa: E402

# swbuild's store, the checkout's work/sw (its /var/sw, where its lines
# say the images are): the images, by name, the build's lines, the
# deferred build's tree and the memo of tags found.
STORE = os.path.join(REPO, "work", "sw")
TREE = os.path.join(STORE, "tree.tar.zst")
FSTAB = os.path.join(STORE, "fstab")
SEEN = os.path.join(STORE, "cache-seen")
LINE = re.compile(r"([A-Za-z0-9._-]+) ([0-9a-f]{64})")
VERIFY = os.environ.get("FLUFFY_VERIFY") == "1"
# A light build's (the light lane's: ci/pipeline.py, FLUFFY_CI_LIGHT).
LIGHT = os.environ.get("FLUFFY_CI_LIGHT") == "1"
# The converge build's round: 2, or 3, the last (ci/step).
ROUND = 3 if os.environ.get("FLUFFY_CI_ROUND") == "3" else 2
POOL = 8  # registry requests at once, for a recipe's images (lang's 200 and more packs)
# swbuild's compile caches, one directory per package (FLUFFY_CCACHE), and
# their layer's media type.
CCACHE = os.path.join(REPO, "work", "ccache")
CCACHE_TYPE = "application/vnd.fluffy.ccache.v1.tar+zstd"


def each(f, items):
    """f of each of items, POOL at once, their results in order; a fatal one
    (fatal's SystemExit) is raised again here."""
    with concurrent.futures.ThreadPoolExecutor(POOL) as pool:
        return list(pool.map(f, items))


def image_file(l):
    """The store's file of the line l's image: by its name, which carries
    its sha256: every line names its image in /var/sw, the store's."""
    return os.path.join(STORE, os.path.basename(l["source"]))


class Cache(registry.Registry):
    """The registry, its tags found remembered (SEEN)."""

    def __init__(self, name, token_file):
        super().__init__(name, token_file, what="cache")
        self.seen = None

    def read_seen(self):
        """SEEN's tags, read at the first lookup: after swbuild build,
        which adds those it finds."""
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
        if self.seen is None:
            self.read_seen()
        if tag in self.seen:
            return self.seen[tag]
        d = super().digest(tag)
        if d and re.fullmatch(r"[A-Za-z0-9._-]+", tag):
            self.seen[tag] = d
            try:
                if not os.path.exists(SEEN):
                    fd = os.open(SEEN, os.O_WRONLY | os.O_CREAT | os.O_EXCL, 0o644)
                    os.fchmod(fd, 0o644)
                    os.close(fd)
                with open(SEEN, "a") as f:
                    f.write(f"{tag} {d}\n")
            except OSError:
                pass
        return d

    def push(self, path, tag, artifact_type, sha256, ccache=None):
        """path, whose sha256 is sha256, as the tag's first layer, unless
        the tag is there already (there: as that image, or fatal; with
        sha256 None, as any, which is kept); ccache, a compile cache's
        tar (ccache_pack) beside path, its second."""
        if self.there(tag, sha256):
            log(f"{tag} is there already" + ("" if sha256 else ": kept as it is"))
            return
        d, f = os.path.split(path)
        files = [f"{f}:application/vnd.fluffy.erofs"]
        if ccache:
            files.append(f"{os.path.relpath(ccache, d)}:{CCACHE_TYPE}")
        t = time.monotonic()
        if not self.oras(["push", "--no-tty", "--artifact-type", artifact_type, f"{self.name}:{tag}", *files], cwd=d):
            if not ccache:
                fatal(f"cache: could not publish {tag}")
            # Best effort: the image without its compile cache.
            log(f"cache: {tag} with its compile cache could not be published: tried without it")
            ccache, files = None, files[:1]
            if not self.oras(["push", "--no-tty", "--artifact-type", artifact_type, f"{self.name}:{tag}", *files], cwd=d):
                fatal(f"cache: could not publish {tag}")
        size = sum(os.path.getsize(x) for x in [path] + ([ccache] if ccache else []))
        log(f"published {tag}: {mib(size)}{' with its compile cache' if ccache else ''}, {time.monotonic() - t:.1f} s")


def swbuild(*args):
    """The checkout's swbuild ARGS, run in the working directory, against
    which its recipe paths are given; its failure, cache.py's."""
    r = subprocess.run(["bash", os.path.join(REPO, "swbuild"), *args])
    if r.returncode:
        sys.exit(r.returncode)


def line(name):
    """name's line in the root's fstab: the one whose image is name's
    (its file named by its sha256, which the plan can't know before the
    build: fstab.image_parts)."""
    l = fstab.by_package(FSTAB).get(name)
    if not l:
        fatal(f"{name}: the fstab has no line of its image")
    return l


def own(name, fstab_file=FSTAB):
    """The lines of the packages the recipe name's build makes, its own
    and its parts' (PARTS), by package, its own first: the lines of
    fstab_file of name's recipe checksum (name's line's), which swbuild
    writes for all of them at once.  The recipe checksum names the recipe
    (its file's name is in it), so no other recipe's line has it."""
    by = fstab.by_package(fstab_file)
    l = by.get(name)
    if not l:
        fatal(f"{name}: {fstab_file} has no line of its image")
    out = {name: l}
    for p, x in by.items():
        if p != name and x["recipe"] == l["recipe"]:
            if not p.startswith(name + "-"):
                fatal(f"{name}: {fstab_file}'s line of {p} has its recipe checksum, but {p} is no part of it")
            out[p] = x
    return out


def tag(name, p, l, kind=None):
    """The tag of p's image, a package of the recipe name, by its line l:
    vetted, or of kind (registry.recipe_tag, with p's part)."""
    return registry.recipe_tag(l["recipe"], kind, None if p == name else p[len(name) + 1:])


def found(cache, l, tag):
    """Whether the cache has tag, which must then be l's image."""
    d = cache.digest(tag)
    if d and d != l["image"]:
        fatal(f"cache: {tag} is not the image of {l['source']}'s line, {l['image']}")
    return bool(d)


def previous(cache, worlds, name):
    """name's previous images, the closest first, each as (whose, its row
    or None), fetched only when asked for: in a light build
    (FLUFFY_CI_LIGHT), the branch's light world of its platform alone (the
    light lane is a line of its own: light is a strict subset of the full
    world, which never builds what light built, so nothing of the full
    worlds is light's previous image); cross, the branch's cross world;
    natively the world before this one (converge's round before, or
    native-1: a seeded build's is its seed's, built with this build's
    toolchain), then the branch's native world, the last build's (what the
    seed didn't build: unkernel-world's own; or the round before's, built
    without a cache layer)."""
    branch = os.environ.get("BUILDKITE_BRANCH", "")
    mode = "cross" if "CROSS" in os.environ else "native"
    if LIGHT:
        recipe = next(r for r, m in world.LIGHT.values() if m == mode)
        yield "the branch's light world's", branch_row(cache, world.branch_tag(branch, "light", world.platform(recipe)), name)
        return
    if mode == "cross":
        yield "the branch's cross world's", branch_row(cache, world.branch_tag(branch, "cross", world.platform("machine-world")), name)
        return
    files = dict(zip(worlds[::2], worlds[1::2]))
    for w in ("--round-1", "--native-1"):
        if w in files:
            yield w[2:] + "'s", fstab.by_package(files[w]).get(name)
            break
    yield "the branch's native world's", branch_row(cache, world.branch_tag(branch, "native", world.arch()), name)


def branch_row(cache, tag, name):
    """name's row in the world the branch tag tag names, fetched and
    verified; None when there is no such world yet, or it is of another
    format (an older one's: as none, as ci/worlds.py's pin takes it).
    Raises on anything else."""
    status, _, _ = cache.get(f"manifests/{tag}", "application/vnd.oci.image.manifest.v1+json")
    if status == 404:
        return None
    if status != 200:
        raise RuntimeError(f"GET manifest {tag}: HTTP {status}")
    path = os.path.join(CCACHE, tag + ".fstab")
    if not world.get(cache, tag, path):
        if os.path.exists(path) and world.format_of(path) not in (None, world.FORMAT_N):
            log(f"compile cache: {tag} is a world of format {world.format_of(path)}, not {world.FORMAT_N}: as none")
            return None
        raise RuntimeError(f"{tag} is not a world manifest signed by a trusted key")
    return fstab.by_package(path).get(name)


def ccache_take(cache, worlds, name):
    """name's compile cache, swbuild's CCACHE/name, as its previous
    image's manifest carries it (previous: vetted, the tag a world's
    row names), the build user's; empty when there is none.  Whatever
    an earlier step on the agent left there goes first.  Best effort, as
    everything about the cache: a cache that can't be taken (the registry,
    a layer that doesn't unpack) is none, and the build goes on.  Said in
    one line."""
    d = os.path.join(CCACHE, name)
    shutil.rmtree(CCACHE, ignore_errors=True)
    os.makedirs(d)
    t = time.monotonic()
    try:
        said = ccache_fetch(cache, worlds, name, d)
    except (Exception, SystemExit) as e:
        # (SystemExit: the registry's helpers end in fatal(), which has
        # said why just above.)
        shutil.rmtree(d, ignore_errors=True)
        os.makedirs(d)
        said = f"none ({e if isinstance(e, Exception) else 'above'}): built without it"
    subprocess.run(["chown", "-R", f"{os.environ['SUDO_UID']}:{os.environ['SUDO_GID']}", d], check=True)
    log(f"compile cache: {name}: {said}, {time.monotonic() - t:.1f} s")


def ccache_fetch(cache, worlds, name, d):
    """Into d, the cache layer of name's closest previous image that has
    one; what was taken, in words.  Raises on anything that goes wrong."""
    missed, seen = [], set()
    for whose, l in previous(cache, worlds, name):
        if not l:
            missed.append(f"{whose}: none")
            continue
        if l["image"] in seen:
            continue
        seen.add(l["image"])
        # Its .built tag first: every image a build step pushes is pushed
        # so, the cache layer with it, and is tagged .checked and vetted
        # only later, in the build's checks and at its end; so the images
        # of the build itself (a seed's, converge's round before) have it
        # alone.  Vetted, too, for an image older than that.
        for tag in (registry.recipe_tag(l["recipe"], "built"), registry.recipe_tag(l["recipe"])):
            status, _, body = cache.get(f"manifests/{tag}", "application/vnd.oci.image.manifest.v1+json")
            if status != 404:
                break
        if status == 404:
            missed.append(f"{whose}: {l['image']}, no longer in the cache")
            continue
        if status != 200:
            raise RuntimeError(f"GET manifest {tag}: HTTP {status}")
        layer = next((x for x in json.loads(body).get("layers") or [] if x.get("mediaType") == CCACHE_TYPE), None)
        if layer:
            break
        missed.append(f"{whose}: {l['image']}, without one")
    else:
        return f"none ({'; '.join(missed)}): empty"
    tz = d + ".tar.zst"
    cache.blob(layer["digest"], tz)
    r = subprocess.run(["tar", "--zstd", "--no-same-owner", "-C", d, "-xf", tz])
    os.remove(tz)
    if r.returncode:
        raise RuntimeError(f"its layer {layer['digest']} doesn't unpack")
    return f"{whose}, {mib(layer['size'])}" + (f" (before it: {'; '.join(missed)})" if missed else "")


def ccache_pack(name):
    """name's compile cache, as the build left it (swbuild keeps only
    what it used), as a tar for its image's manifest (CCACHE/name.tar.zst):
    sorted, numeric owners 0 (the times stay: ccache's eviction reads
    them)."""
    d, tz = os.path.join(CCACHE, name), os.path.join(CCACHE, name + ".tar.zst")
    r = subprocess.run(f"tar --sort=name --numeric-owner --owner=0 --group=0 -C '{d}' -cf - . | zstd -q -3 -T0 -o '{tz}'",
                       shell=True)
    if r.returncode:
        log(f"compile cache: {name}'s doesn't pack: its image published without it")
        return None
    return tz


def build(cache, worlds, recipe, before=None):
    """before, converge's: the lines of PKG's packages in the round
    before's world (own), which their images must be."""
    name = os.path.basename(recipe)
    if not VERIFY:
        ccache_take(cache, worlds, name)
        os.environ["FLUFFY_CCACHE"] = "1"
    swbuild("build", "--defer-check", "--resolve-unvetted", *(["--rebuild"] if VERIFY else []), *worlds, recipe)
    lines = own(name)
    l = lines[name]
    if VERIFY:
        verify(cache, name, lines)
        return
    if before:
        if sorted(before) != sorted(lines):
            fatal(f"NOT CONVERGED: {name} made {' '.join(sorted(lines))} in round {ROUND}, "
                  f"but {' '.join(sorted(before))} in round {ROUND - 1}")
        bad = [p for p in lines if lines[p]["image"] != before[p]["image"]]
        if bad and ROUND == 3:
            if os.path.exists(TREE):
                os.remove(TREE)
            fatal("\n".join("NOT CONVERGED: " + differs(p, lines[p], before[p]) +
                            f"; the image built is {keep(lines[p], 'converge')}" for p in bad))
        if l["recipe"] == before[name]["recipe"]:
            log(f"CONVERGED: {name}'s inputs came out of round {ROUND - 1} as they went in")
            if os.path.exists(TREE):
                os.remove(TREE)
            return
    # Cached: every image's tag there, all vetted or all .built.
    cached = None
    t = time.monotonic()
    for k in (None, "built"):
        tags = [tag(name, p, x, k) for p, x in lines.items()]
        if all(each(lambda xt: found(cache, *xt), zip(lines.values(), tags))):
            cached = tags
            break
    log(f"cache: {len(lines)} images looked up: {time.monotonic() - t:.1f} s")
    if cached:
        log(f"CACHED({' '.join(cached)})")
    else:
        section("PUBLISH")
        # The tree is this build's: swbuild removes an old one before it
        # builds.  A tree isn't reproducible (it keeps its files' times),
        # and one there already is of a build of the same recipe, whose
        # image is: it is kept, whatever its digest (a retried step's, say).
        if os.path.exists(TREE):
            cache.push(TREE, registry.recipe_tag(l["recipe"], "tree"), "application/vnd.fluffy.tree.v1", None)
        cc = ccache_pack(name)
        each(lambda px: cache.push(image_file(px[1]), tag(name, *px, "built"), "application/vnd.fluffy.image.v1", px[1]["image"],
                                   cc if px[0] == name else None),
             lines.items())
    if os.path.exists(TREE):
        os.remove(TREE)
    shutil.rmtree(CCACHE, ignore_errors=True)
    if before:
        for p, x in lines.items():
            if x["image"] == before[p]["image"]:
                log(f"CONVERGED: {p} built in round {ROUND} as round {ROUND - 1}'s image, {x['image']}")
            else:
                log(f"ROUND 2 DIFFERS: {differs(p, x, before[p])}; published, round 3 decides")


def mib(n):
    """n bytes, in MiB to a tenth, as swbuild says sizes."""
    return f"{n / 1048576:.1f} MiB"


def differs(name, l, before):
    """How name's image of this round, its line l, differs from the round
    before's, its line before."""
    return (f"{name} built in round {ROUND} (recipe {l['recipe']}) as {l['image']}, "
            f"but round {ROUND - 1} (recipe {before['recipe']}) as {before['image']}")


def keep(l, d):
    """l's image copied into d (in the checkout, the agent's user's), as
    the step's artifact; its path."""
    kept = os.path.join(d, os.path.basename(l["source"]))
    os.makedirs(d, exist_ok=True)
    shutil.copyfile(image_file(l), kept)
    uid, gid = os.environ.get("SUDO_UID"), os.environ.get("SUDO_GID")
    if uid and gid:
        for f in (d, kept):
            os.chown(f, int(uid), int(gid))
    return kept


def verify(cache, name, lines):
    """A verify build's: each image just built (lines: own) against the
    one vetted."""
    if os.path.exists(TREE):
        os.remove(TREE)
    bad = []
    wants = each(lambda pl: cache.digest(tag(name, *pl)), lines.items())
    for (p, l), want in zip(lines.items(), wants):
        vetted = tag(name, p, l)
        if not want:
            fatal(f"verify {p}: the cache has no {vetted}, the image to compare with")
        if l["image"] == want:
            log(f"REPRODUCED({vetted}): {want}")
            continue
        bad.append(f"NOT REPRODUCED: {p} built as {l['image']}, but {vetted} is {want}; the image built is {keep(l, 'verify')}")
    if bad:
        fatal("\n".join(bad))


def settled(cache, l):
    """Whether l's image is vetted or .checked already (logged which):
    nothing left to check."""
    vetted, checked_ = (registry.recipe_tag(l["recipe"], k) for k in (None, "checked"))
    if found(cache, l, vetted):
        log(f"VETTED({vetted})")
        return True
    if found(cache, l, checked_):
        log(f"CHECKED({checked_}, earlier)")
        return True
    return False


# How long a check step waits for its build's .built tag to show: the
# build step published it before the check could start (the check waits on
# it), but the registry can answer a lookup made moments after the push
# as if it weren't there yet.  Build 321's x86_64 check-libgcc asked 0.5 s
# after build-libgcc's push, which itself had looked the tag up and missed
# it minutes before, and was told there was none.
BUILT_WAIT = 120  # seconds, at most
BUILT_EVERY = 5  # seconds between lookups


def need_built(cache, l, name, what):
    """l's image's .built tag, which what (check, checked) of name needs:
    fatal unless the cache has it within BUILT_WAIT seconds."""
    built = registry.recipe_tag(l["recipe"], "built")
    for waited in range(0, BUILT_WAIT + 1, BUILT_EVERY):
        if found(cache, l, built):
            if waited:
                log(f"{what} {name}: {built} showed after {waited} s")
            return built
        if waited < BUILT_WAIT:
            time.sleep(BUILT_EVERY)
    fatal(f"{what} {name}: the cache has no {built} (build-{name} publishes it), {BUILT_WAIT} s after asking")


def check(cache, worlds, recipe, piece=None):
    name = os.path.basename(recipe)
    l = line(name)
    if settled(cache, l):
        return
    built = need_built(cache, l, name, "check")
    checked, tree = (registry.recipe_tag(l["recipe"], k) for k in ("checked", "tree"))
    d = cache.digest(tree)
    if not d:
        # A .built image with no tree: published by something other than a
        # CI build step (the arm64 workflow before Buildkite, Buildkite #279).
        # The tree made again by building PKG again, which must come out as
        # the same images, as a verify build's must, and published.
        log(f"check {name}: the cache has no {tree}: {name} built again for it")
        was = own(name)
        swbuild("build", "--defer-check", "--rebuild", *worlds, recipe)
        again = own(name)
        bad = [f"NOT REPRODUCED: {p} built again as {again[p]['image']}, but {tag(name, p, x, 'built')} is "
               f"{x['image']}; the image built is {keep(again[p], 'check')}"
               for p, x in was.items() if again[p]["image"] != x["image"]]
        if bad:
            fatal("\n".join(bad))
        cache.push(TREE, tree, "application/vnd.fluffy.tree.v1", None)
        d = cache.digest(tree)
    t = time.monotonic()
    cache.blob("sha256:" + d, TREE)
    log(f"cache: the tree fetched: {mib(os.path.getsize(TREE))}, {time.monotonic() - t:.1f} s")
    swbuild("check", *worlds, recipe, *([piece] if piece else []))
    if piece:
        # A piece alone checks nothing: checked marks the package, once
        # every piece of its CHECKS passed.
        log(f"PASSED({name}: {piece})")
        return
    section("PUBLISH")
    if not cache.tag(built, checked, l["image"]):
        fatal(f"cache: could not tag {checked}")
    log(f"CHECKED({checked})")


def checked(cache, recipe):
    """A package with CHECKS, every piece of which passed (the pipeline's
    check-<pkg>, after its pieces'): its image tagged .checked."""
    name = os.path.basename(recipe)
    l = line(name)
    if settled(cache, l):
        return
    built = need_built(cache, l, name, "checked")
    checked_ = registry.recipe_tag(l["recipe"], "checked")
    section("PUBLISH")
    if not cache.tag(built, checked_, l["image"]):
        fatal(f"cache: could not tag {checked_}")
    log(f"CHECKED({checked_}: every piece of {name}'s CHECKS)")


def unsettled(name, plan_file, lines, pkgs):
    p = {q["name"]: q for q in plan.read(plan_file)["packages"]}
    for n in pkgs:
        if n not in p:
            fatal(f"unsettled: no package {n} in the plan")
    by = fstab.by_package(lines)
    want = [n for n in pkgs if p[n]["check"] or p[n]["checks"]]
    for n in want:
        if n not in by:
            fatal(f"unsettled: {lines} has no line of {n}'s image")
    reg = registry.Registry(name, None, what="cache")
    with concurrent.futures.ThreadPoolExecutor(8) as pool:
        done = list(pool.map(lambda n: settled(reg, by[n]), want))
    for n, d in zip(want, done):
        if not d:
            print(n)


def converged(plan_file, before, after, pkgs):
    the_plan = plan.read(plan_file)
    recipe_of, packages = plan.recipe_of(the_plan), plan.packages_of(the_plan)
    one, two = fstab.by_package(before), fstab.by_package(after)
    bad, changed = [], []
    for n in pkgs:
        if n not in recipe_of:
            fatal(f"converged: no package {n} in {plan_file}")
        if n not in one or n not in two:
            fatal(f"converged: no line of {n}'s image in {before if n not in one else after}")
        if two[n]["image"] == one[n]["image"]:
            log(f"CONVERGED: {n} cached in round {ROUND} as round {ROUND - 1}'s image, {one[n]['image']}")
            continue
        bad.append(differs(n, two[n], one[n]) + f"; round {ROUND}'s is in the cache, by its recipe")
        if recipe_of[n] not in changed:
            changed.append(recipe_of[n])
    if bad and ROUND == 3:
        fatal("\n".join("NOT CONVERGED: " + b for b in bad))
    for b in bad:
        log(f"ROUND 2 DIFFERS: {b}; round 3 decides")
    print("".join(p + "\n" for r in changed for p in packages[r]), end="")


def before_lines(worlds, recipe):
    """converge's: the lines of RECIPE's packages in its native-1, the
    round before's world (own)."""
    files = dict(zip(worlds[::2], worlds[1::2]))
    if "--round-1" not in files or "CROSS" in os.environ:
        fatal("converge is native, and takes the round before's world as --round-1")
    return own(os.path.basename(recipe), files["--round-1"])


def main(args):
    kind = args[0] if args else ""
    if kind == "unsettled" and len(args) >= 3:
        name = os.environ.get("FLUFFY_CACHE_REGISTRY")
        if not name:
            fatal("unsettled reads the cache: FLUFFY_CACHE_REGISTRY is not set")
        unsettled(name, args[1], args[2], args[3:])
        return
    if kind == "converged" and len(args) >= 5:
        converged(args[1], args[2], args[3], args[4:])
        return
    worlds, rest = plan.world_args(args[1:])
    if kind not in ("build", "check", "checked", "converge") or not 1 <= len(rest) <= (2 if kind == "check" else 1):
        fatal(f"Usage: {sys.argv[0]} build|check|checked|converge [--native-1|--round-1 FSTAB] [--cross FSTAB] <recipe> (check: [<piece>]) "
              "| unsettled PLAN FSTAB PKG... | converged PLAN BEFORE AFTER PKG...")
    recipe = rest[0]
    name, token_file = os.environ.get("FLUFFY_CACHE_REGISTRY"), os.environ.get("FLUFFY_CACHE_TOKEN_FILE")
    if not name or not token_file or not os.access(token_file, os.R_OK):
        fatal(f"{kind} is for CI steps: it needs FLUFFY_CACHE_REGISTRY and a readable FLUFFY_CACHE_TOKEN_FILE")
    section("PREPARE")
    cache = Cache(name, token_file)
    if kind == "check":
        check(cache, worlds, *rest)
    elif kind == "converge":
        build(cache, worlds, recipe, before_lines(worlds, recipe))
    elif kind == "build":
        build(cache, worlds, recipe)
    else:
        checked(cache, recipe)


if __name__ == "__main__":
    main(sys.argv[1:])
