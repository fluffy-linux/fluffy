#!/usr/bin/env python3
"""ci/pipeline.py steps|verify PLAN ...: CI's steps as Buildkite
pipelines, in JSON (which YAML includes), for `buildkite-agent pipeline
upload`: the one place a step is made (its key, its command and the
environment it passes on, retry, timeout, artifacts and queue).  Each is
an architecture's (FLUFFY_CI_ARCH: see Architectures).  PLAN is
the records of `swbuild plan [WORLDS] RECIPE...` in a file (ci/step runs
the plan); RECIPE..., the targets, recipe files' paths, as swbuild takes
them, all in one directory, where every package's recipe is.

steps PLAN [--held N --gates] [--build PKG]... [--check PKG]...
[--check-builds] [--converge PKG]... DIR RECIPE...: the steps of the work the plan step (or the
converge step) found, as pipelines DIR/1.json, DIR/2.json, ..., each of
at most UPLOAD steps (Buildkite takes 500 jobs an upload), a package's
steps never split, uploaded in that order: an upload goes right after
the step that makes it, so each later one lands ahead of the ones before,
and the first holds the wait and the gates, which so come after every
step.  Printed: how many jobs, how many pipelines, and the jobs reserved:
the jobs, and the converge-PKG steps the converge step may upload later
(one a package of a native world), each with every retry it can have
(retry's limit), so that no retry of this half can take the build past
Buildkite's QUOTA jobs, which it counts retries in and refuses past
mid-build.  With --gates (the plan step's), and the jobs the build holds
already for this architecture (--held N: those its other halves
reserved), a reserve past its SHARE of QUOTA is fatal, nothing written;
converge's steps are reserved by its half's plan step.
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
                --converge: round 2's image of it to build, with round 1's
                world as native-1, which must be round 1's image (ci/step
                converge-build)

--gates (the plan step's): after the steps, a wait, then CI's own
policy, which the plan doesn't carry, for world's recipe alone
(promote.py promotes it alone, and refuses anything else):
  boot-test     world's images booted under KVM (an architecture of
                BOOTS alone, as install-test)
  boot-test-system
                the same, for the packages kept from the start
                (KEEP=system) alone: the least system boots
and, for a native world:
  converge      round 2: every package resolved again with round 1's
                world as native-1; each whose image is to be built a
                converge-<pkg> step, uploaded before the next wait
                (ci/step converge)
  (a wait)
  promote       --hold: the whole plan checked for vetting, and the world
                published as world.<commit> alone, nothing vetted, the
                branch's tag not moved (a commit is all or nothing)
  install-test  once promote has passed: swctl installs the world on a
                bare VM (natively, the branch's last world first, upgraded
                to this one by its own swctl), adds world and removes it,
                each booted
  advance       once the install test has passed: promote again, without
                --hold: the plan vetted, the branch's tag moved
                (an architecture CI doesn't boot yet has no install test
                to hold for: its promote, without --hold, does this)
and, for a cross world:
  (a wait)
  promote       the whole plan vetted at once, and the world's manifest
                published
  plan          once cross-promote has passed, the native half of the same
                build planned (ci/step plan with no CROSS: a world without
                CROSS is native; cross is kept to prove the bootstrap),
                its steps uploaded into this build, before its unlock: a
                commit's cross and native worlds are one build, under one
                lock (user, 2026-12-06: "I still prefer native to be in
                line and not asynchronous")
A seed's gate is its seeded-plan, after the wait (see Steps).  No
pipeline is written when there is no step.

verify PLAN RECIPE...: a verify build's pipeline (FLUFFY_VERIFY=1), of a
commit already promoted, static: its build steps alone, none waiting for
another (each builds its package again from the commit's own world,
ci/worlds.py own, and compares the image with the one vetted:
ci/cache.py), keeping the image that differs as an artifact (verify/);
no check, boot test or promote.  A cross verify build plans its native
half at once (plan, waiting for nothing).

The cross half's steps are the same, each key with cross- before it: the
native half, Fluffy's real build, has the plain keys (the user, 2026-12-06:
"native is our real goal").  A step whose agent is lost is retried.

Architectures.  A build builds each architecture of
.buildkite/pipeline.yml's (fluffyci.world.PLATFORMS: x86_64, aarch64)
as halves of its own, in parallel, the way a multi-architecture
container image is built: its cross plan step, on its own runners
(swbuild's recipe checksums are the machine's architecture's: X-Fluffy-
Arch), uploads the same steps every architecture has, each key ending in
-ARCH (build-gcc-aarch64, cross-promote-x86_64), on ARCH's queues; the
retries, timeouts and test pieces are the same.  Each upload is one
group, labelled ARCH, which Buildkite merges into the group the
uploading step is in (pipeline.yml's group of ARCH): a group's waits
wait for its own steps alone, so neither architecture's gates wait for
the other's builds.  Its join comes after both (pipeline.yml).  Only the
boot tests and the install test are an architecture's own (BOOTS): CI
boots x86_64's worlds under KVM; aarch64's (QEMU's virt machine and
AAVMF, without KVM) is work still to do, so its halves have no boot
gate yet.  Each architecture's halves reserve their jobs against SHARE,
QUOTA shared out alike, whatever the other reserves, and so whenever it
does: the two halves plan at once.

Environment: FLUFFY, FLUFFY_CI_ARCH and CROSS, passed on to every step
(but the native half's plan, which plans with no CROSS); FLUFFY_CI_SEED
and FLUFFY_CI_SEEDED (see Steps); FLUFFY_CI_QUEUE_<ARCH>, the queue of
every step of ARCH; FLUFFY_CI_PROMOTE_QUEUE_<ARCH>, the queue of its
promote steps alone, whose agents hold the world's signing key; unset,
the steps name no queue, and take the cluster's default.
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

# A step builds or checks one package: the slowest, check-gcc, takes about
# an hour on gha's runners, so a step at twice that is wedged.  A job that
# times out ends with exit status -1, as one whose agent was lost does, and
# both are retried.
RETRY = {"automatic": [{"exit_status": -1, "limit": 2}]}
UPLOAD = 500  # steps an upload at most: Buildkite's 500 jobs an upload
QUOTA = 4000  # jobs a build at most, retries included: Buildkite's
SHARE = QUOTA // len(world.PLATFORMS)  # an architecture's halves' jobs at most
# The architectures whose worlds CI boots: KVM, on gha's x86_64 runners.
BOOTS = ("x86_64",)


def literal(s):
    """s with Buildkite's interpolation of $ escaped."""
    return s.replace("$", "$$")


def step_key(s):
    return re.sub(r"[^a-zA-Z0-9_-]", "_", s)


class Steps:
    """The steps of a half of a build, PLAN's, each a dict as Buildkite
    takes it, whose command is ci/step's with the build's environment.

    A native half with no native-1 (the branch's first native world) is
    seeded (ci/step plan sets FLUFFY_CI_SEED): its builds once, as the
    seed, then its plan again with the seed as native-1 (seeded-plan:
    FLUFFY_CI_SEEDED, which every step of that half carries), so that what
    it promotes is built by a native toolchain and converge checks its
    fixed point (the user, 2026-12-06: "add another build if no native to
    converge in that case").  The seed is built, not tested: what it
    builds is."""

    def __init__(self, plan, recipes):
        if not recipes or len({os.path.dirname(r) for r in recipes}) != 1:
            fatal(f"{sys.argv[0]}: the recipes are not all in one directory")
        self.plan, self.recipes = plan, recipes
        self.arch = os.environ.get("FLUFFY_CI_ARCH", "")
        if self.arch not in world.PLATFORMS:
            fatal(f"{sys.argv[0]}: FLUFFY_CI_ARCH names no architecture ({' '.join(world.PLATFORMS)}): {self.arch!r}")
        # Its queues: every step's, and promote's (see Environment).
        self.queue = os.environ.get("FLUFFY_CI_QUEUE_" + self.arch)
        self.promote_queue = os.environ.get("FLUFFY_CI_PROMOTE_QUEUE_" + self.arch)
        # The targets, as the steps that take them all pass them on.
        self.tq = "".join(" " + shlex.quote(r) for r in recipes)
        # The build's FLUFFY, the half's architecture and CROSS, for
        # ci/step to pass on.
        env = ""
        if os.environ.get("FLUFFY"):
            env += "FLUFFY=" + shlex.quote(os.environ["FLUFFY"]) + " "
        env += "FLUFFY_CI_ARCH=" + self.arch + " "
        self.native_env = env
        if "CROSS" in os.environ:
            env += "CROSS=" + shlex.quote(os.environ["CROSS"]) + " "
        self.seed = os.environ.get("FLUFFY_CI_SEED") == "1"
        if self.seed:
            env += "FLUFFY_CI_SEED=1 "
        elif os.environ.get("FLUFFY_CI_SEEDED") == "1":
            env += "FLUFFY_CI_SEEDED=1 "
        self.cmd = env + "ci/step"
        # The cross half's keys are its own (cross-), and the seed's
        # (seed-): the native half, the real build, runs in the same build
        # after them, under the plain keys.
        self.half = "cross-" if plan["mode"] == "cross" else "seed-" if self.seed else ""

    def recipe(self, pkg):
        """pkg's recipe, in the targets' directory, quoted."""
        return shlex.quote(os.path.join(os.path.dirname(self.recipes[0]), pkg))

    def key(self, name):
        """The key of the step NAME (its half's own, cross- or seed-,
        before it) of this architecture."""
        return step_key(f"{name}-{self.arch}")

    def queued(self, s, queue):
        """s, on queue (none: the cluster's default)."""
        if queue:
            s["agents"] = {"queue": queue}
        return s

    def step(self, key, command, deps=(), **more):
        s = {"label": self.half + key, "key": self.key(self.half + key), "command": literal(command),
             "timeout_in_minutes": 120, **more, "retry": RETRY}
        if deps:
            s["depends_on"] = [self.key(self.half + d) for d in deps]
        return self.queued(s, self.queue)

    def plan_step(self, name, more_env, deps):
        """NAME: the native half planned in this build (no CROSS), with
        MORE_ENV, after DEPS (steps' names, as key takes them); retried as
        every step is."""
        s = {"label": name, "key": self.key(name), "command": literal(self.native_env + more_env + "ci/step plan" + self.tq),
             "timeout_in_minutes": 30, "retry": RETRY}
        if deps:
            s["depends_on"] = [self.key(d) for d in deps]
        return self.queued(s, self.queue)

    def build(self, pkg, deps):
        """build-PKG, after the build steps of deps."""
        return [self.step(f"build-{pkg}", f"{self.cmd} build {self.recipe(pkg)}", [f"build-{d}" for d in deps])]

    def check(self, pkg, built):
        """pkg's check steps, by the plan's: a step a piece of its CHECKS
        (CHECK PIECE), and checked once every piece passed; or its CHECK;
        after build-PKG when built."""
        if self.seed:
            fatal("ci/pipeline.py: the seed is built, not checked")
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

    def converge(self, pkg):
        if self.plan["mode"] != "native":
            fatal("ci/pipeline.py: converge is native")
        return [self.step(f"converge-{pkg}", f"{self.cmd} converge-build {self.recipe(pkg)}",
                          artifact_paths=["converge/*.squashfs"])]

    def gates(self):
        """The wait and CI's gates after it, world's alone (see above)."""
        if self.seed:
            return [{"wait": None}, self.plan_step("seeded-plan", "FLUFFY_CI_SEEDED=1 ", [])]
        if self.plan["targets"] != ["world"]:
            return []
        out = [{"wait": None}]
        boots = self.arch in BOOTS
        # Twice, the same steps on two sets: world, and the packages its
        # lines keep (X-fluffy.keep, from the recipes' KEEP=system), the
        # least a system boots with.  Both must reach login: and a running
        # state (nitro's services settled, none failed); world's also
        # sends a report of the boot (--analyze).  Each takes the world's lines
        # (ci/step world_rows) and deploys its targets and all they NEED
        # (swbuild deploy; with no target, the kept set: the fstab's).  A
        # short limit, so that a wedged boot cannot hold an agent
        # (boot-test.sh's own limit for the boot is 3 minutes).
        tests = {"boot-test": " --analyze" + self.tq,
                 "boot-test-system": ""} if boots else {}
        for label, args in tests.items():
            out.append(self.step(label, self.cmd + " boot-test" + args, timeout_in_minutes=15,
                                 artifact_paths=["boot-test/*.log", "boot-test/grub.cfg*",
                                                 "boot-test/boot-analyze.txt"]))
        native = self.plan["mode"] == "native"
        if native:
            # A world that doesn't reach its fixed point in one round fails
            # (the user, 2026-12-06: "converge failure = build failure").
            out.append(self.step("converge", self.cmd + " converge" + self.tq, timeout_in_minutes=30))
        # (One wait, with no gate before it: aarch64's cross half.)
        if out[-1] != {"wait": None}:
            out.append({"wait": None})
        # Natively promote holds (--hold: world.<commit> published alone)
        # for the install test, which installs it by that tag: swctl
        # installs it on a bare VM (the world's kept packages), adds world,
        # removes it, each booted, then adds and removes world on the
        # running system; the installer installs native worlds.  A short
        # limit, for each boot's own is 3 minutes.  Then advance vets it
        # and moves the branch's tag: nothing of a half is vetted before
        # all its tests pass.  An architecture CI doesn't boot yet has
        # none to hold for: its promote vets the world and moves the tag.
        if native and not boots:
            promoters = [self.step("promote", self.cmd + " promote" + self.tq)]
            out += promoters
        elif native:
            promoters = [self.step("promote", self.cmd + " promote --hold" + self.tq),
                         self.step("advance", self.cmd + " promote" + self.tq, ["install-test"])]
            out += [promoters[0],
                    self.step("install-test", self.cmd + " install-test", ["promote"], timeout_in_minutes=45,
                              artifact_paths=["install-test/*.fstab", "install-test/*.fstab.world",
                                              "install-test/*.sh", "install-test/*/*.log",
                                              "install-test/*/grub.cfg"]),
                    promoters[1]]
        else:
            # The native half: once the cross world is promoted (it pins
            # it), in this build, under its lock.
            promoters = [self.step("promote", self.cmd + " promote" + self.tq)]
            out += [promoters[0], self.plan_step("plan", "", ["cross-promote"])]
        for s in promoters:
            self.queued(s, self.promote_queue)
        return out

    def verify(self):
        out = [self.step(f"build-{s['pkg']}", f"{self.cmd} build {self.recipe(s['pkg'])}",
                         artifact_paths=["verify/*.squashfs"])
               for s in self.plan["steps"] if s["kind"] == "build"]
        if self.plan["mode"] == "cross":
            out.append(self.plan_step("plan", "", []))
        return out


def pipeline(arch, steps):
    """The pipeline of steps, in JSON, a step a line: one group, labelled
    arch, which Buildkite merges into the uploading step's own (see
    Architectures)."""
    return ('{"steps": [{"group": ' + json.dumps(arch) + ', "steps": [\n' +
            ",\n".join(json.dumps(s) for s in steps) + "\n]}]}")


def write(steps, args):
    """The units asked for, in plan order, each package's steps one, in
    pipelines of at most UPLOAD steps; the gates in the first."""
    names = {p["name"] for p in steps.plan["packages"]}
    for kind in ("build", "check", "converge"):
        for pkg in getattr(args, kind):
            if pkg not in names:
                fatal(f"ci/pipeline.py: no package {pkg} in the plan")
    built, after = set(args.build), fluffyci.plan.after(steps.plan)
    checks = {p["name"]: p for p in steps.plan["packages"]}
    # What each build here waits for, all the way down, within the cone:
    # a build step depends on those of its own that none of the others
    # already waits for (fewer keys, the same order).
    below, units = {}, []
    for p in (p["name"] for p in steps.plan["packages"]):
        direct = [d for d in after[p] if d in built]
        below[p] = set(direct).union(*(below[d] for d in direct))
        if p in built:
            units.append(steps.build(p, [d for d in direct if not any(d in below[e] for e in direct)]))
        if p in args.check or (args.check_builds and p in built and (checks[p]["check"] or checks[p]["checks"])):
            units.append(steps.check(p, p in built))
        if p in args.converge:
            units.append(steps.converge(p))
    gates = steps.gates() if args.gates else []
    jobs = sum(1 for u in units + [gates] for s in u if "key" in s)
    later = len(names) if any(s.get("key") == steps.key("converge") for s in gates) else 0
    reserved = (jobs + later) * (1 + RETRY["automatic"][0]["limit"])
    if args.gates and args.held + reserved > SHARE:
        fatal(f"ci/pipeline.py: {jobs} jobs (and {later} converge steps it may add), with every retry {reserved}, "
              f"and the {args.held} its architecture's other halves hold already, could pass {steps.arch}'s {SHARE} "
              f"(Buildkite's {QUOTA} jobs a build, shared by {len(world.PLATFORMS)} architectures): nothing uploaded")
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
            f.write(pipeline(steps.arch, ss) + "\n")
    print(jobs, len(out), reserved)


def main(args):
    usage = (f"Usage: {sys.argv[0]} steps PLAN [--held N --gates] [--build PKG]... [--check PKG]... [--check-builds] "
             "[--converge PKG]... "
             "DIR <recipe...> | verify PLAN <recipe...>")
    if len(args) < 2 or args[0] not in ("steps", "verify"):
        fatal(usage)
    plan = fluffyci.plan.read(args[1])
    if args[0] == "verify":
        steps = Steps(plan, args[2:])
        print(pipeline(steps.arch, steps.verify()))
    else:
        p = argparse.ArgumentParser(prog=f"{sys.argv[0]} steps PLAN", usage=usage)
        p.add_argument("--held", type=int)
        p.add_argument("--gates", action="store_true")
        p.add_argument("--check-builds", action="store_true")
        for kind in ("build", "check", "converge"):
            p.add_argument("--" + kind, action="append", default=[])
        p.add_argument("dir")
        p.add_argument("recipes", nargs="+")
        a = p.parse_args(args[2:])
        if a.gates != (a.held is not None):
            fatal("ci/pipeline.py: --held N goes with --gates, the plan step's, alone")
        if not os.path.isdir(a.dir):
            fatal(f"ci/pipeline.py: no directory {a.dir}")
        write(Steps(plan, a.recipes), a)


if __name__ == "__main__":
    main(sys.argv[1:])
