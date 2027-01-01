#!/usr/bin/env python3
"""ci/pipeline.py steps|verify PLAN ...: CI's steps as Buildkite
pipelines, in JSON (which YAML includes), for `buildkite-agent pipeline
upload`: the one place a step is made (its key, its command and the
environment it passes on, retry, timeout, artifacts and queue).  Each is
a phase's of an architecture's (see Phases).  PLAN is the records of
`swbuild plan [WORLDS] RECIPE...` in a file (ci/step runs the plan);
RECIPE..., the targets, recipe files' paths, as swbuild takes them, all in
one directory, where every package's recipe is.

steps PLAN [--held N] [--gates|--converged|--seed] [--build PKG]...
[--check PKG]... [--check-builds] [--converge PKG]... [--boot-tests] DIR
RECIPE...: the steps of the work the plan step (or a converge build's
converge or converged step) found, as pipelines DIR/1.json, DIR/2.json,
..., each of at most UPLOAD steps (Buildkite takes 500 jobs an upload), a
package's steps never split, uploaded in that order: an upload goes right
after the step that makes it, so each later one lands ahead of
the ones before, and the first holds the wait and the gates, which so come
after every step.  Printed: how many jobs, how many pipelines, and the
jobs reserved: the jobs, each with every retry it can have (retry's
limit), so that no retry can take the build past Buildkite's QUOTA jobs,
which it counts retries in and refuses past mid-build.  With the jobs the
build holds already (--held N: those its earlier uploads reserved, the
seed trigger's before its seeded plan's), a reserve past QUOTA is fatal, nothing
written: a phase that outgrows its build fails loudly before it starts.
  build-<pkg>   --build: its image to build, after the build steps of the
                packages it waits for (the plan's after=, those no other
                one waits for) that are built here too (--build): the
                affected cone, uploaded at once;
                a build step whose image the cache has by then (early
                cutoff) only stores its line (ci/step build)
  check-<pkg>   --check, or --check-builds and a --build package with a
                CHECK or CHECKS: its CHECK, after build-<pkg> when that is
                a step here; for a package with CHECKS, a step
                check-<pkg>:<piece> per piece and check-<pkg> after them
                all, which marks it checked; one whose image is vetted or
                .checked by then does nothing (ci/cache.py)
  converge-<pkg>
                --converge (the converge build's): its image of this round
                (2, or 3: FLUFFY_CI_ROUND) to build, with the round
                before's world as native-1, compared with that world's
                image (ci/step converge-build); after the converge-<pkg>
                steps of the packages it waits for (PLAN's after=, the
                round's: swbuild plan --round-1) that
                are converged here too (--converge), as build-<pkg>'s
  boot-test, boot-test-system, smoke, unkernel-boot-test
                --boot-tests (the converge build's round 3): the boot
                tests of the gates below, on round 2's world

A step is a recipe's: a part's package (PARTS: the plan's part-of=) named
by --build, --check or --converge is its recipe's, whose one build step
makes all its packages, and whose check steps check that one build.

--gates: after the steps, a wait, then CI's own policy, which the plan
doesn't carry, for world recipes alone, each an end state (promote.py
promotes them alone, one at a time, and refuses anything else:
fluffyci.world.RECIPES).  The cross build's, cross-world's, nothing to
boot and nobody's to install (NOTES, "Cross builds what builds with
itself"):
  cross-promote, cross-sign, cross-publish
                the whole plan vetted at once, and the world's manifest
                published (commit-<commit>.<arch>.cross, which the native
                builds pin)
The native build's end state is machine-world, a machine's.  Targets that
aren't all world recipes have no gates.  Its gates are its boot tests:
  boot-test     world's images booted (boot-test.sh: under QEMU, with
                KVM where the runner has it)
  boot-test-system
                the same, for the package system alone (sw/system:
                the base a system boots)
  smoke         each package's smoke test, run with it and what it NEEDS
                alone (ci/smoke)
  (a wait)
  converge      the converge build, triggered, and waited for (async:
                false): round 2, every package resolved again with round
                1's world as native-1, and round 3, with round 2's, only
                when round 2 didn't converge; a world that doesn't reach
                its fixed point by round 3 fails the build (the user,
                2026-12-06: "converge failure = build failure"; 2026-12-14,
                "Round 3 iff round 2 didn't converge").  It reads this
                build's meta-data (its rows, worlds and targets) and its
                seed's world, an artifact, by this build's id
                (FLUFFY_CI_NATIVE_BUILD).
The converge build's: --converged, after its converge-<pkg> steps, a
wait and the round decided once they have passed (ci/step converged);
--gates, from the step that finds the world converged (its converge
step's, or a converged step's), after its steps:
  (a wait)
  promote       each end state's, --hold: its plan checked for vetting,
                and its world published as commit-<commit>.<platform>
                alone, nothing vetted, the branch's tag not moved (a
                commit is all or nothing)
  install-test  once world's promote has passed: swctl installs the world
                on a bare VM (natively, the branch's last world first,
                upgraded to this one by its own swctl), adds world and
                removes it, each booted
  needs-check   each end state's, once it is published: whether what its
                files use is named in their packages' NEEDS
                (tools/needs-check).  It reports: findings (status 3) are
                an annotation and a soft failure (NEEDS_CHECK)
  advance       each end state's, once every end state's promote, its
                needs-check and the install test have passed: promote
                again, without --hold: the plan vetted, the branch's tag
                moved
A seed build has no gate (see Steps).  No pipeline is written when there
is no step.

The build for a platform that no machine runs (FLUFFY_CI_FOR:
fluffyci.world.FOR), unkernel-world's, whose programs are WebAssembly's:
each package built once, by its machine's finished world, so there is
nothing to seed and nothing to converge.  Its gates, their keys unkernel-
before the names above:
  unkernel-boot-test
                the seed of unkernel-system made from the world's rows
                (ci/unkernel-seed --deploy) and booted under Node, on
                Unkernel's kernel, through its SDK, as the page boots it
                (ci/unkernel-boot.mjs)
  unkernel-compare
                each package's files beside those of the same package of
                the world that built it (ci/compare.py)
  (a wait)
  unkernel-promote, unkernel-sign, unkernel-publish,
  unkernel-needs-check, unkernel-advance
                as the converge build's

The light lane's builds (FLUFFY_CI_LIGHT=1; NOTES, "Light: a small
browser world first, the full world behind it"), native as the full ones
behind them: their build steps alone, no check (the full build runs
every one); and their own gates, for their light world recipes
(fluffyci.world.LIGHT), no boot test of their own and no converge build,
each its world's promote (unchecked, held: ci/promote.py) and then its
test, on the world as published:
  light-promote, light-sign, light-publish, light-needs-check, light-test
                light-world's: swctl installs it on a bare VM, adds vim,
                removes it, each booted (install-test.sh --light)
  unkernel-light-promote, unkernel-light-sign, unkernel-light-publish,
  unkernel-light-needs-check, unkernel-light-test
                unkernel-light-world's, built for wasm64: its seed booted
                under Node, as the page boots it, vim added and removed by
                its swctl, over the network (ci/unkernel-boot-test --add
                vim)
The lane's join (ci/promote.py --join --light) moves the light tags once
every platform's light test has passed: .buildkite/pipeline.yml.

The converge build's round 3 (FLUFFY_CI_ROUND=3: round 2 changed an
image, ci/step converge), whose steps' keys have round-3- before them
(its converge-<pkg> steps would meet round 2's): its converge-<pkg> steps
and converged step, and from the step that starts it, the checks
(--check) of each recipe whose round-2 image the world now takes and the
boot tests (--boot-tests) of round 2's world; then its gates, which
promote round 2's world (ci/step world_rows).

verify PLAN RECIPE...: a verify build's pipeline (FLUFFY_VERIFY=1), of a
commit already promoted, static: its build steps alone, none waiting for
another (each builds its package again, with the worlds the commit's own
was built with, ci/worlds.py own, and compares the image with the one
vetted: ci/cache.py), keeping the image that differs as an artifact (verify/);
no check, boot test or promote.

Phases.  A commit's build (.buildkite/pipeline.yml) is, for each
architecture (fluffyci.world.ARCHES: x86_64), its cross build, then its
light native build and, by that, the light build for each platform that
no machine runs (wasm64), then its native build, which triggers its
converge build, and by its world wasm64's full one,
each a build of its own (the fluffy-phase pipeline: .buildkite/phase.yml),
with Buildkite's QUOTA jobs a build to itself (the user, 2026-12-11: "we
split the jobs up to give us plenty of room not to hit buildkite limits as
we add more packages").  So a step's key is its own within its build:
build-gcc, boot-test.  A phase runs on its architecture's runners (swbuild's
recipe checksums are the machine's architecture's: X-Fluffy-Arch).

Environment: FLUFFY, FLUFFY_CI_ARCH, CROSS and FLUFFY_CI_LIGHT, passed
on to every step; FLUFFY_CI_FOR, a platform no machine runs, which the
phase builds for by its machine's finished world (fluffyci.world.FOR), and
FLUFFY_CI_TOOLS, that world's commit when it isn't this build's (a phase
tried alone), passed on too;
FLUFFY_CI_SEED and FLUFFY_CI_SEEDED (see Steps); FLUFFY_CI_ROUND, 3 in
the converge build's round 3, passed on to every step uploaded then;
FLUFFY_CI_STEP, the
phase's one step (plan, or converge: phase.yml); FLUFFY_CI_QUEUE, the
queue of every step (unset, the steps name no queue, and take the
cluster's default), and FLUFFY_CI_SIGN_QUEUE, of the sign step alone, a
Buildkite hosted queue whose jobs alone may read the world's signing key
(publishing; required where a world is published); FLUFFY_CI_NATIVE_BUILD, the
converge build's native build; BUILDKITE_COMMIT, BUILDKITE_BRANCH,
BUILDKITE_BUILD_ID and BUILDKITE_BUILD_NUMBER, for the converge build's
trigger.
"""
import argparse
import json
import os
import re
import shlex
import sys

sys.dont_write_bytecode = True
sys.path.insert(0, os.path.dirname(os.path.realpath(__file__)))
import fluffyci.plan  # noqa: E402
from fluffyci import fatal, world  # noqa: E402

# A job that times out ends with exit status -1, as one whose agent was
# lost does; one whose runner gets no checkout, with git's 128 (GitHub
# answers a runner's address with 403 now and then): all are retried, the
# latter on another runner, as one that failed takes no more jobs.
RETRY = {"automatic": [{"exit_status": [-1, 128], "limit": 2}]}
# needs-check's findings (status 3, which no failure to check has) don't
# stop the build yet: there are some in every world.  Once there are none,
# this goes, and they do.
NEEDS_CHECK = {"soft_fail": [{"exit_status": 3}]}
# A step builds or checks one package.  The slowest is llvm's build with an
# empty compile cache, about 140 minutes on an x86_64 runner (worked out: a
# kernel takes 2.3 times as long there as on the PC where llvm's took 56),
# so a step past this is wedged.
STEP_MINUTES = 240
UPLOAD = 500  # steps an upload at most: Buildkite's 500 jobs an upload
SIGNING_KEY_NAME = "toushun.fstab"  # the world's key, etc/sw/toushun.fstab.pub
QUOTA = 4000  # jobs a build at most, retries included: Buildkite's


def literal(s):
    """s with Buildkite's interpolation of $ escaped."""
    return s.replace("$", "$$")


def step_key(s):
    return re.sub(r"[^a-zA-Z0-9_-]", "_", s)


class Steps:
    """The steps of a phase's build, PLAN's, each a dict as Buildkite
    takes it, whose command is ci/step's with the build's environment.

    A native build that would take anything from the cross world (the
    branch's first does, with no native-1) is seeded (ci/step
    plan; --seed): it triggers the seed, a build of its own
    (FLUFFY_CI_SEED: the cross world's packages built natively, once, each step in it, no gate),
    waits for it, then plans again with the seed as native-1 (seeded-plan:
    FLUFFY_CI_SEEDED, which every step of that build carries), so that what
    it promotes is built by a native toolchain and converge checks its
    fixed point (the user, 2026-12-06: "add another build if no native to
    converge in that case").  The seed is built, not tested: what it
    builds is.  A build of its own, as converge is, for Buildkite's
    4,000 jobs a build (the user, 2026-12-21: "Same steps just organized
    to give us breathing room for future packages")."""

    def __init__(self, plan, recipes):
        if not recipes or len({os.path.dirname(r) for r in recipes}) != 1:
            fatal(f"{sys.argv[0]}: the recipes are not all in one directory")
        self.plan, self.recipes = plan, recipes
        self.arch = os.environ.get("FLUFFY_CI_ARCH", "")
        if self.arch not in world.ARCHES:
            fatal(f"{sys.argv[0]}: FLUFFY_CI_ARCH names no architecture ({' '.join(world.ARCHES)}): {self.arch!r}")
        # Its queues: every step's, and the sign step's (see Environment).
        self.queue = os.environ.get("FLUFFY_CI_QUEUE")
        self.sign_queue = os.environ.get("FLUFFY_CI_SIGN_QUEUE")
        # The converge build's own (its converge step's) or the plan step's.
        self.converging = os.environ.get("FLUFFY_CI_STEP") == "converge"
        # The targets, as the steps that take them all pass them on.
        self.tq = "".join(" " + shlex.quote(r) for r in recipes)
        # The build's FLUFFY, its architecture and CROSS, for
        # ci/step to pass on.
        env = ""
        if os.environ.get("FLUFFY"):
            env += "FLUFFY=" + shlex.quote(os.environ["FLUFFY"]) + " "
        env += "FLUFFY_CI_ARCH=" + self.arch + " "
        # Built for a platform no machine runs (fluffyci.world.FOR), by its
        # machine's finished world (this commit's, or FLUFFY_CI_TOOLS's).
        self.built_for = world.built_for()
        if self.built_for:
            env += "FLUFFY_CI_FOR=" + self.built_for + " "
            if os.environ.get("FLUFFY_CI_TOOLS"):
                env += "FLUFFY_CI_TOOLS=" + shlex.quote(os.environ["FLUFFY_CI_TOOLS"]) + " "
        # The light lane's (see the module's doc).
        self.light = os.environ.get("FLUFFY_CI_LIGHT") == "1"
        if self.light:
            env += "FLUFFY_CI_LIGHT=1 "
        self.seeded = os.environ.get("FLUFFY_CI_SEEDED") == "1"
        if "CROSS" in os.environ:
            env += "CROSS=" + shlex.quote(os.environ["CROSS"]) + " "
        self.seed = os.environ.get("FLUFFY_CI_SEED") == "1"
        if self.seed and self.seeded:
            fatal(f"{sys.argv[0]}: a build is the seed (FLUFFY_CI_SEED) or seeded (FLUFFY_CI_SEEDED), not both")
        if self.seed:
            env += "FLUFFY_CI_SEED=1 "
        elif self.seeded:
            env += "FLUFFY_CI_SEEDED=1 "
        # The converge build's round 3 (see the module's doc), its steps' own.
        self.round = os.environ.get("FLUFFY_CI_ROUND", "")
        if self.round not in ("", "3") or (self.round and not self.converging):
            fatal(f"{sys.argv[0]}: FLUFFY_CI_ROUND is the converge build's (FLUFFY_CI_STEP=converge), and 3: "
                  f"{self.round!r}, in a build whose step is {os.environ.get('FLUFFY_CI_STEP')!r}")
        if self.round:
            env += "FLUFFY_CI_ROUND=3 "
        self.cmd = env + "ci/step"
        # Round 3's keys are its own (round-3-), after round 2's in the
        # converge build.
        self.prefix = "round-3-" if self.round else ""

    def recipe(self, pkg):
        """pkg's recipe, in the targets' directory, quoted."""
        return shlex.quote(os.path.join(os.path.dirname(self.recipes[0]), pkg))

    def key(self, name):
        """The key of the step NAME."""
        return step_key(name)

    def queued(self, s, queue):
        """s, on queue (none: the cluster's default)."""
        if queue:
            s["agents"] = {"queue": queue}
        return s

    def step(self, key, command, deps=(), **more):
        s = {"label": self.prefix + key, "key": self.key(self.prefix + key), "command": literal(command),
             "timeout_in_minutes": STEP_MINUTES, **more, "retry": RETRY}
        if deps:
            s["depends_on"] = [self.key(self.prefix + d) for d in deps]
        return self.queued(s, self.queue)

    def build(self, pkg, deps):
        """build-PKG, after the build steps of deps.  A free runner takes a
        build before a check (priority): other builds wait for it, but
        only the end of the lane for a check."""
        return [self.step(f"build-{pkg}", f"{self.cmd} build {self.recipe(pkg)}", [f"build-{d}" for d in deps],
                          priority=1)]

    def check(self, pkg, built):
        """pkg's check steps, by the plan's: a step a piece of its CHECKS
        (CHECK PIECE), and checked once every piece passed; or its CHECK;
        after build-PKG when built."""
        if self.seed:
            fatal("ci/pipeline.py: the seed is built, not checked")
        if self.light:
            fatal("ci/pipeline.py: the light lane builds, and checks nothing")
        out = []
        for s in self.plan["steps"]:
            if s["pkg"] != pkg or s["kind"] == "build":
                continue
            key = s["id"].replace(":", "-", 1)
            if s["kind"] == "check":
                piece = " " + shlex.quote(s["piece"]) if "piece" in s else ""
                out.append(self.step(key, f"{self.cmd} check {self.recipe(pkg)}{piece}",
                                     [f"build-{pkg}"] if built else []))
            elif s["kind"] == "checked":
                out.append(self.step(key, f"{self.cmd} checked {self.recipe(pkg)}",
                                     [a.replace(":", "-", 1) for a in s["after"]]))
            else:
                fatal(f"ci/pipeline.py: a step of a kind it doesn't know: {s['kind']}")
        if not out:
            fatal(f"ci/pipeline.py: {pkg} has no check in the plan")
        return out

    def converge(self, pkg, deps):
        """converge-PKG, after the converge steps of deps."""
        if self.plan["mode"] != "native":
            fatal("ci/pipeline.py: converge is native")
        return [self.step(f"converge-{pkg}", f"{self.cmd} converge-build {self.recipe(pkg)}",
                          [f"converge-{d}" for d in deps], artifact_paths=["converge/*.erofs"])]

    def converged(self):
        """The wait, then converged: the converge build's round decided,
        its converge-<pkg> steps passed (ci/step converged)."""
        return [{"wait": None}, self.step("converged", self.cmd + " converged" + self.tq, timeout_in_minutes=30)]

    def ends(self):
        """The end states: the targets, when each is a world recipe
        (fluffyci.world.RECIPES), in the plan's order; else none, and no
        gates."""
        t = self.plan["targets"]
        return t if all(x in world.RECIPES for x in t) else []

    def end_key(self, end, name):
        """The key of an end state's gate NAME: machine-world's NAME,
        another's with its name before it (unkernel-world's
        unkernel-NAME)."""
        return name if end == "machine-world" else end.removesuffix("-world") + "-" + name

    def boot_tests(self):
        """The boot tests, each end state's.  machine-world's, twice, the
        same steps on two sets: machine-world, and the package system alone
        (sw/system), the least a system boots with.  Both must reach
        login: and a running state (nitro's services settled, none
        failed); machine-world's also sends a report of the boot (--analyze).
        Each takes the world's lines (ci/step world_rows) and deploys its
        targets and all they NEED (swbuild deploy, which adds the package
        system to any targets, each set in its group: system, default).
        A short limit, so that a wedged boot cannot hold an agent
        (boot-test.sh's own limit for the boot is 3 minutes).
        And its smoke tests (ci/step smoke), which take no boot: each
        package's own, over the whole world every time, so that one built
        before is tested with what it NEEDS as built now.
        unkernel-world's, once: the seed of unkernel-system from the
        world's lines, booted under Node with the kernel and SDK beside it
        (ci/step unkernel-boot-test), the seed, its data disk's template
        and the kernels kept as artifacts, with seed.json (seed/*: the
        SDK's directory not; the images pipeline publishes its own, of the
        signed world).  And its files compared with those of the world that
        built it (ci/step unkernel-compare), which take no boot."""
        out = []
        for end in self.ends():
            if end == "machine-world":
                tests = {"boot-test": " --analyze " + self.recipe("machine-world"),
                         "boot-test-system": ""}
                out += [self.step(label, self.cmd + " boot-test" + args, timeout_in_minutes=15,
                                  artifact_paths=["boot-test/*.log", "boot-test/grub.cfg*",
                                                  "boot-test/boot-analyze.txt"])
                        for label, args in tests.items()]
                out.append(self.step("smoke", self.cmd + " smoke", timeout_in_minutes=30))
            else:
                out.append(self.step(self.end_key(end, "boot-test"), self.cmd + " unkernel-boot-test",
                                     timeout_in_minutes=20,
                                     artifact_paths=["unkernel-boot-test/*.log", "unkernel-boot-test/seed/*"]))
                out.append(self.step(self.end_key(end, "compare"), self.cmd + " unkernel-compare",
                                     timeout_in_minutes=30))
        return out

    def converge_trigger(self):
        """The native build's last gate: its converge build (see --gates),
        triggered and waited for, its environment this build's, and this
        build's id, whose meta-data it reads."""
        need = {k: os.environ.get(k) for k in
                ("BUILDKITE_COMMIT", "BUILDKITE_BRANCH", "BUILDKITE_BUILD_ID", "BUILDKITE_BUILD_NUMBER")}
        missing = [k for k, v in need.items() if not v] + ([] if self.queue else ["FLUFFY_CI_QUEUE"])
        if missing:
            fatal(f"ci/pipeline.py: the converge build's trigger takes {' '.join(missing)}")
        env = {"FLUFFY_CI_STEP": "converge", "FLUFFY_CI_ARCH": self.arch,
               "FLUFFY_CI_TARGET": " ".join(self.recipe(t) for t in self.plan["targets"]),
               "FLUFFY_CI_QUEUE": self.queue, "FLUFFY_CI_NATIVE_BUILD": need["BUILDKITE_BUILD_ID"]}
        if self.sign_queue:
            env["FLUFFY_CI_SIGN_QUEUE"] = self.sign_queue
        if self.seeded:
            env["FLUFFY_CI_SEEDED"] = "1"
        return {"label": "converge", "key": self.key("converge"), "trigger": "fluffy-phase",
                "build": {"commit": need["BUILDKITE_COMMIT"], "branch": literal(need["BUILDKITE_BRANCH"]),
                          "message": f"{self.arch} converge (fluffy-phase #{need['BUILDKITE_BUILD_NUMBER']})",
                          "env": {k: literal(v) for k, v in env.items()}}}

    def seeding(self):
        """A seeded native build's (see the class's doc): its seed, the
        plan's targets (cross-world: ci/step plan),
        triggered and waited for, its environment this build's; then, after
        the wait, seeded-plan, the build's targets planned again with the
        seed's world as native-1."""
        need = {k: os.environ.get(k) for k in ("BUILDKITE_COMMIT", "BUILDKITE_BRANCH", "BUILDKITE_BUILD_NUMBER")}
        missing = [k for k, v in need.items() if not v] + ([] if self.queue else ["FLUFFY_CI_QUEUE"])
        if missing:
            fatal(f"ci/pipeline.py: the seed build's trigger takes {' '.join(missing)}")
        if self.seed or self.seeded or self.converging or "CROSS" in os.environ:
            fatal("ci/pipeline.py: only a native build's plan seeds")
        env = {"FLUFFY_CI_STEP": "plan", "FLUFFY_CI_ARCH": self.arch, "FLUFFY_CI_SEED": "1",
               "FLUFFY_CI_TARGET": " ".join(self.recipe(t) for t in self.plan["targets"]),
               "FLUFFY_CI_QUEUE": self.queue}
        seed = {"label": "seed", "key": self.key("seed"), "trigger": "fluffy-phase",
                "build": {"commit": need["BUILDKITE_COMMIT"], "branch": literal(need["BUILDKITE_BRANCH"]),
                          "message": f"{self.arch} seed (fluffy-phase #{need['BUILDKITE_BUILD_NUMBER']})",
                          "env": {k: literal(v) for k, v in env.items()}}}
        return [seed, {"wait": None},
                self.step("seeded-plan", "FLUFFY_CI_SEEDED=1 " + self.cmd + " plan" + self.tq, timeout_in_minutes=30)]

    def gates(self):
        """The wait and CI's gates after it, the end states' alone (see
        above); none in a seed build, which the build that triggered it
        waits for."""
        if self.seed:
            return []
        ends = self.ends()
        if not ends:
            return []
        out = [{"wait": None}]
        if self.light:
            # The light lane's: each light world promoted, held and
            # unchecked, then tested as published (see the module's doc).
            for end in ends:
                if not world.light(end):
                    fatal(f"ci/pipeline.py: the light lane promotes light worlds alone, not {end}")
                test = "unkernel-light-test" if end == "unkernel-light-world" else "light-test"
                out += self.publishing("", end)
                out.append(self.step(self.end_key(end, "test"), f"{self.cmd} {test} {self.recipe(end)}",
                                     [self.end_key(end, "publish")], timeout_in_minutes=60,
                                     artifact_paths=[f"{test}/*.log", f"{test}/*/*.log", f"{test}/*.fstab",
                                                     f"{test}/seed/seed.json"]))
            return out
        if self.converging:
            # The converge build's: each end state's promote holds
            # (--hold: commit-<commit>.<platform> published alone), world's
            # for the install test, which installs it by that tag: swctl
            # installs it on a bare VM (the package system, its group's),
            # adds world, removes it, each booted, then adds and removes
            # world on the running system; the installer installs native
            # worlds.  Then each advance vets its world and moves its
            # branch's tag, once every end state is held and the install
            # test has passed: nothing is vetted before all the tests
            # pass.  Advance finds the world published already: it vets
            # and moves the tag, and has nothing to sign.
            for end in ends:
                out += self.publishing("--hold", end)
            # Every advance after the same: the install test and every end
            # state's needs-check, each after its publish.
            after = [self.end_key(end, "needs-check") for end in ends]
            if "machine-world" in ends:
                out.append(self.step("install-test", self.cmd + " install-test", ["publish"], timeout_in_minutes=90,
                                     artifact_paths=["install-test/*.fstab", "install-test/*.fstab.world",
                                                     "install-test/*.sh", "install-test/*/*.log",
                                                     "install-test/*/grub.cfg"]))
                after.insert(0, "install-test")
            out += [self.step(self.end_key(end, "advance"), self.cmd + " promote " + self.recipe(end), after)
                    for end in ends]
            return out
        if self.plan["mode"] == "cross":
            for end in ends:
                out += self.publishing("", end)
            return out
        if self.built_for:
            # (See the module's doc.)
            out += self.boot_tests() + [{"wait": None}]
            for end in ends:
                out += self.publishing("--hold", end)
            out += [self.step(self.end_key(end, "advance"), self.cmd + " promote " + self.recipe(end),
                              [self.end_key(e, "needs-check") for e in ends]) for end in ends]
            return out
        return out + self.boot_tests() + [{"wait": None}, self.converge_trigger()]

    def publishing(self, hold, end):
        """END's promote [--hold], its world signed by sign, published by
        publish (ci/promote.py's three steps), and then, a native one,
        looked through by needs-check.  sign runs on the hosted
        sign queue (FLUFFY_CI_SIGN_QUEUE), whose jobs alone may read the
        signing key's Buildkite secret: the key is never where a build
        runs.  With no checkout there, the step carries ci/sign-world as
        its command."""
        if not self.sign_queue:
            fatal(f"{sys.argv[0]}: a world is published by the sign step, on FLUFFY_CI_SIGN_QUEUE, which is unset")
        with open(os.path.join(fluffyci.REPO, "ci", "sign-world")) as f:
            signer = f.read()
        promote_key, sign_key, publish_key = (self.end_key(end, k) for k in ("promote", "sign", "publish"))
        sign = "\n".join([
            "set -euo pipefail",
            "buildkite-agent artifact download 'world/*' . --step " + self.key(self.prefix + promote_key),
            "if test ! -f world/world.fstab; then echo 'sign: nothing to sign'; exit 0; fi",
            "cat > sign-world <<'SIGN_WORLD'",
            signer.rstrip("\n"),
            "SIGN_WORLD",
            "umask 077",
            f"printf '%s\\n' \"$FLUFFY_WORLD_SIGNING_KEY\" > {SIGNING_KEY_NAME}.sec",
            "unset FLUFFY_WORLD_SIGNING_KEY",
            f"bash sign-world {SIGNING_KEY_NAME}.sec world/world.fstab world/world.fstab.sig",
            f"rm -f {SIGNING_KEY_NAME}.sec",
            "buildkite-agent artifact upload world/world.fstab.sig",
        ])
        promote = self.step(promote_key, self.cmd + " promote" + (" " + hold if hold else "") + " " + self.recipe(end),
                            artifact_paths=["world/*"])
        sign = {"label": self.prefix + sign_key, "key": self.key(self.prefix + sign_key),
                "depends_on": [self.key(self.prefix + promote_key)], "command": literal(sign),
                "agents": {"queue": self.sign_queue}, "checkout": {"skip": True},
                "secrets": {"FLUFFY_WORLD_SIGNING_KEY": "WORLD_SIGNING_KEY"},
                "timeout_in_minutes": 10, "retry": RETRY}
        publish = self.step(publish_key, self.cmd + " publish " + self.key(self.prefix + promote_key) + " "
                            + self.key(self.prefix + sign_key), [sign_key])
        out = [promote, sign, publish]
        if self.plan["mode"] != "cross":
            out.append(self.step(self.end_key(end, "needs-check"), f"{self.cmd} needs-check {self.recipe(end)}",
                                 [publish_key], timeout_in_minutes=30, **NEEDS_CHECK))
        return out

    def verify(self):
        return [self.step(f"build-{s['pkg']}", f"{self.cmd} build {self.recipe(s['pkg'])}",
                          artifact_paths=["verify/*.erofs"])
                for s in self.plan["steps"] if s["kind"] == "build"]


def pipeline(steps):
    """The pipeline of steps, in JSON, a step a line."""
    return '{"steps": [\n' + ",\n".join(json.dumps(s) for s in steps) + "\n]}"


def write(steps, args):
    """The units asked for, in plan order, each recipe's steps one, in
    pipelines of at most UPLOAD steps; the gates in the first.  A part
    (PARTS) asked for is its recipe (part-of), whose steps build it."""
    recipe = fluffyci.plan.recipe_of(steps.plan)
    asked = {}
    for kind in ("build", "check", "converge"):
        for pkg in getattr(args, kind):
            if pkg not in recipe:
                fatal(f"ci/pipeline.py: no package {pkg} in the plan")
        asked[kind] = {recipe[p] for p in getattr(args, kind)}
    built, after = asked["build"], fluffyci.plan.after(steps.plan)
    cone = built | asked["converge"]
    checks = {p["name"]: p for p in steps.plan["packages"]}
    # What each build (or converge) here waits for, all the way down,
    # within the cone: its step depends on those of its own that none of
    # the others already waits for (fewer keys, the same order).
    below, units = {}, []
    for p in (p["name"] for p in steps.plan["packages"] if "part-of" not in p):
        direct = [d for d in after[p] if d in cone]
        below[p] = set(direct).union(*(below[d] for d in direct))
        deps = [d for d in direct if not any(d in below[e] for e in direct)]
        if p in built:
            units.append(steps.build(p, deps))
        if p in asked["check"] or (args.check_builds and p in built and (checks[p]["check"] or checks[p]["checks"])):
            units.append(steps.check(p, p in built))
        if p in asked["converge"]:
            units.append(steps.converge(p, deps))
    if args.boot_tests:
        units.append(steps.boot_tests())
    gates = steps.gates() if args.gates else steps.converged() if args.converged else steps.seeding() if args.seed else []
    jobs = sum(1 for u in units + [gates] for s in u if "key" in s)
    reserved = jobs * (1 + RETRY["automatic"][0]["limit"])
    if args.held + reserved > QUOTA:
        fatal(f"ci/pipeline.py: {jobs} jobs, with every retry {reserved}, and the {args.held} the build holds "
              f"already, could pass Buildkite's {QUOTA} jobs a build: nothing uploaded")
    out, room = [[]], UPLOAD - len(gates)
    for u in units:
        if len(u) > room:
            out.append([])
            room = UPLOAD
        out[-1] += u
        room -= len(u)
    out[0] += gates
    if not out[0]:
        out = []
    for i, ss in enumerate(out, 1):
        with open(os.path.join(args.dir, f"{i}.json"), "w") as f:
            f.write(pipeline(ss) + "\n")
    print(jobs, len(out), reserved)


def main(args):
    usage = (f"Usage: {sys.argv[0]} steps PLAN [--held N] [--gates|--converged|--seed] [--build PKG]... [--check PKG]... "
             "[--check-builds] [--converge PKG]... [--boot-tests] "
             "DIR <recipe...> | verify PLAN <recipe...>")
    if len(args) < 2 or args[0] not in ("steps", "verify"):
        fatal(usage)
    plan = fluffyci.plan.read(args[1])
    if args[0] == "verify":
        steps = Steps(plan, args[2:])
        print(pipeline(steps.verify()))
    else:
        p = argparse.ArgumentParser(prog=f"{sys.argv[0]} steps PLAN", usage=usage)
        p.add_argument("--held", type=int, default=0)
        g = p.add_mutually_exclusive_group()
        g.add_argument("--gates", action="store_true")
        g.add_argument("--converged", action="store_true")
        g.add_argument("--seed", action="store_true")
        p.add_argument("--check-builds", action="store_true")
        p.add_argument("--boot-tests", action="store_true")
        for kind in ("build", "check", "converge"):
            p.add_argument("--" + kind, action="append", default=[])
        p.add_argument("dir")
        p.add_argument("recipes", nargs="+")
        a = p.parse_args(args[2:])
        if not os.path.isdir(a.dir):
            fatal(f"ci/pipeline.py: no directory {a.dir}")
        write(Steps(plan, a.recipes), a)


if __name__ == "__main__":
    main(sys.argv[1:])
