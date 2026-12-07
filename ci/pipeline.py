#!/usr/bin/env python3
"""ci/pipeline.py --cover FILE [WORLDS] RECIPE...: CI's build of the
packages of RECIPEs (recipe files' paths, as swbuild takes them, all in
one directory) as a Buildkite pipeline, in JSON (which YAML includes), for
`buildkite-agent pipeline upload`, from `swbuild plan [WORLDS] RECIPE...`;
and into FILE the build's cover, which the plan step stores as the
build's meta-data cover: a line per package, "PKG [DEP...]", the build
steps whose rows cover what build-PKG mounts from this build (see cover).
WORLDS, natively: --native-1 FSTAB (not at bootstrap) --cross FSTAB, the
build's pinned worlds (ci/worlds.py), from which a native build takes
every other mount.

Each plan step becomes a Buildkite step, which ci/step runs, given the
recipe of its package (in the targets' directory, as swbuild finds it):
  build-<pkg>   with the rows of the build steps its line of the cover
                names
  check-<pkg>   after build-<pkg>; for a package with CHECKS, a step
                check-<pkg>:<piece> per piece, after build-<pkg>, and
                check-<pkg>, after them all, which marks it checked
then CI's own policy, which the plan doesn't carry, for world's recipe
alone (promote.py promotes it alone, and refuses anything else):
  boot-test     after every build: world's images booted under KVM
  boot-test-system
                the same, for the packages kept from the start
                (KEEP=system) alone: the least system boots
  promote       after every build, check and boot test: the whole plan
                vetted at once, and the world's manifest published (a
                commit is all or nothing)
and, for a native world:
  converge-<pkg>
                round 2, after every build: the package built again
                with round 1's world as native-1, every mount round 1's
                image, which must give round 1's image (ci/cache.py
                converge); promote waits for them all
  promote       --hold: the world published as world.<commit> alone,
                nothing vetted, the branch's tag not moved
  install-test  once promote has passed: swctl installs the world on a
                bare VM (natively, the branch's last world first, upgraded
                to this one by its own swctl), adds world and removes it,
                each booted
  advance       once the install test has passed: promote again, without
                --hold: the plan vetted, the branch's tag moved
and, for a cross world:
  plan          once cross-promote has passed, the native half of the same
                build planned (ci/step plan with no CROSS: a world without
                CROSS is native; cross is kept to prove the bootstrap),
                its steps uploaded into this build, before its unlock: a
                commit's cross and native worlds are one build, under one
                lock (user, 2026-12-06: "I still prefer native to be in
                line and not asynchronous")
The cross half's steps are the same, each key with cross- before it: the
native half, Fluffy's real build, has the plain keys (the user, 2026-12-06:
"native is our real goal").
A step whose agent is lost is retried.

With FLUFFY_VERIFY=1, a verify build of a commit already promoted: its
build steps alone, none waiting for another (each builds its package
again from the commit's own world, ci/worlds.py own, and compares the
image with the one vetted: ci/cache.py), keeping the image that differs
as an artifact (verify/); no check, boot test or promote.  A cross
verify build plans its native half at once (plan, waiting for nothing).

Environment: FLUFFY and CROSS, passed on to every step (but the
native half's plan, which plans with no CROSS); FLUFFY_VERIFY; FLUFFY_CI_QUEUE,
the queue of every step; FLUFFY_CI_PROMOTE_QUEUE, the queue of promote
alone, whose agents hold the world's signing key.
"""
import functools
import json
import os
import re
import shlex
import sys

sys.dont_write_bytecode = True
sys.path.insert(0, os.path.dirname(os.path.realpath(__file__)))
import fluffyci.plan  # noqa: E402
from fluffyci import fatal  # noqa: E402



def literal(s):
    """s with Buildkite's interpolation of $ escaped."""
    return s.replace("$", "$$")


def step_key(s):
    return re.sub(r"[^a-zA-Z0-9_-]", "_", s)


def cover(plan):
    """For each package, the fewest build steps whose rows cover what its
    build mounts from this build (the build steps its own waits for:
    cross, all it mounts; natively, only rule (2)'s): build-Q's rows (its
    out) are those of Q's whole plan, Q and what its build so mounts, with
    their plans; so, biggest plan first (then by name), each not covered
    yet."""
    after = {s["pkg"]: [a.split(":", 1)[1] for a in s["after"]] for s in plan["steps"] if s["kind"] == "build"}

    @functools.cache
    def plan_of(p):
        return frozenset({p}).union(*(plan_of(d) for d in after[p]))

    out = {}
    for name in (p["name"] for p in plan["packages"]):
        covered, out[name] = set(), []
        for d in sorted(after[name], key=lambda d: (-len(plan_of(d)), d)):
            if d not in covered:
                out[name].append(d)
                covered |= plan_of(d)
    return out


def main(args):
    if len(args) < 3 or args[0] != "--cover":
        fatal(f"Usage: {sys.argv[0]} --cover FILE [--native-1 FSTAB] [--cross FSTAB] <recipe...>")
    cover_file = args[1]
    worlds, recipes = fluffyci.plan.world_args(args[2:])
    if not recipes or len({os.path.dirname(r) for r in recipes}) != 1:
        fatal(f"{sys.argv[0]}: the recipes are not all in one directory")
    plan = fluffyci.plan.load(recipes, worlds=worlds)
    targets = plan["targets"]

    def recipe(pkg):
        return os.path.join(os.path.dirname(recipes[0]), pkg)

    # The targets, as the steps that take them all pass them on.
    tq = "".join(" " + shlex.quote(r) for r in recipes)

    # The build's FLUFFY and CROSS, for ci/step to pass on.
    env = ""
    if os.environ.get("FLUFFY"):
        env += "FLUFFY=" + shlex.quote(os.environ["FLUFFY"]) + " "
    native_env = env
    if "CROSS" in os.environ:
        env += "CROSS=" + shlex.quote(os.environ["CROSS"]) + " "
    # A native half with no native-1 (the branch's first native world) is
    # seeded (ci/step plan sets FLUFFY_CI_SEED): its builds once, as the
    # seed, then its plan again with the seed as native-1 (seeded-plan:
    # FLUFFY_CI_SEEDED, which every step of that half carries), so that
    # what it promotes is built by a native toolchain and converge checks
    # its fixed point (the user, 2026-12-06: "add another build if no
    # native to converge in that case").
    seed = os.environ.get("FLUFFY_CI_SEED") == "1"
    if seed:
        env += "FLUFFY_CI_SEED=1 "
    elif os.environ.get("FLUFFY_CI_SEEDED") == "1":
        env += "FLUFFY_CI_SEEDED=1 "
    step_cmd = env + "ci/step"
    # The cross half's keys are its own (cross-), and the seed's (seed-):
    # the native half, the real build, runs in the same build after them,
    # under the plain keys.
    half = "cross-" if plan["mode"] == "cross" else "seed-" if seed else ""
    # A step builds or checks one package: the slowest, check-gcc, takes
    # about an hour on gha's runners, so a step at twice that is wedged.  A
    # job that times out ends with exit status -1, as one whose agent was
    # lost does, and both are retried.
    retry = {"automatic": [{"exit_status": -1, "limit": 2}]}
    steps = []

    def step(key, command, deps, **more):
        s = {"label": half + key, "key": step_key(half + key), "command": literal(command),
             "timeout_in_minutes": 120, **more, "retry": retry}
        if deps:
            s["depends_on"] = [step_key(half + d) for d in deps]
        steps.append(s)
        return s

    def key(ref):
        kind, pkg = ref.split(":", 1)
        return f"{kind}-{pkg}"

    def plan_step(key, more_env, deps):
        """KEY: the native half planned in this build (no CROSS), with
        MORE_ENV, after DEPS; retried as every step is."""
        s = {"label": key, "key": key, "command": literal(native_env + more_env + "ci/step plan" + tq),
             "timeout_in_minutes": 30, "retry": retry}
        if deps:
            s["depends_on"] = deps
        steps.append(s)

    def native_plan(deps):
        """The native half planned in this build, after DEPS."""
        plan_step("plan", "", deps)

    verify = os.environ.get("FLUFFY_VERIFY") == "1"
    builds, checks, rows_from = [], [], cover(plan)
    with open(cover_file, "w") as f:
        f.writelines(" ".join([p["name"], *rows_from[p["name"]]]) + "\n" for p in plan["packages"])
    for s in plan["steps"]:
        p = shlex.quote(recipe(s["pkg"]))
        if verify:
            if s["kind"] == "build":
                step(key(s["id"]), f"{step_cmd} build {p}", [], artifact_paths=["verify/*.squashfs"])
            continue
        if seed and s["kind"] != "build":
            # (The seed is built, not tested: what it builds is.)
            continue
        if s["kind"] == "build":
            cmd = f"{step_cmd} build {p}"
            builds.append(key(s["id"]))
        elif s["kind"] == "check":
            # A piece of the package's CHECKS (CHECK PIECE), or its CHECK.
            cmd = f"{step_cmd} check {p}" + (" " + shlex.quote(s["piece"]) if "piece" in s else "")
            checks.append(key(s["id"]))
        elif s["kind"] == "checked":
            # Once every piece of its CHECKS passed: the package checked.
            cmd = f"{step_cmd} checked {p}"
            checks.append(key(s["id"]))
        else:
            fatal(f"ci/pipeline.py: a step of a kind it doesn't know: {s['kind']}")
        step(key(s["id"]), cmd, [key(a) for a in s["after"]])

    if verify and plan["mode"] == "cross":
        native_plan([])
    elif seed:
        # The seed's builds alone, then the native half planned again on it.
        plan_step("seeded-plan", "FLUFFY_CI_SEEDED=1 ", [step_key(half + b) for b in builds])
    elif not verify and targets == ["world"]:
        # After every build, whose rows it boots (natively, world's own
        # build need not come last).  A short limit, so that a wedged boot
        # cannot hold an agent (boot-test.sh's own limit for the boot is
        # 3 minutes).
        # Twice, the same steps on two sets: world, and the packages its
        # lines keep (X-fluffy.keep, from the recipes' KEEP=system), the
        # least a system boots with.  Both must reach login: and systemd's
        # running state; world's also sends systemd-analyze's report
        # (--analyze: a script that needs bash, coreutils and gzip, which
        # the least system needn't have).  Each takes the world's lines
        # (ci/step world_rows) and deploys its targets and all they NEED
        # (swbuild deploy; with no target, the kept set: the fstab's).
        boots = {"boot-test": " --analyze" + tq,
                 "boot-test-system": " --of" + tq}
        for label, args in boots.items():
            step(label, step_cmd + " boot-test" + args, builds, timeout_in_minutes=15,
                 artifact_paths=["boot-test/*.log", "boot-test/grub.cfg*", "boot-test/boot-analyze.txt",
                                 "boot-test/boot-plot.svg"])
        # converge: natively, round 2, a step per package, after every
        # build (round 1's world is all of their rows): a world that
        # doesn't reach its fixed point in one round fails (the user,
        # 2026-12-06: "converge failure = build failure").
        converges = []
        if plan["mode"] == "native":
            for p in plan["packages"]:
                converges.append(f"converge-{p['name']}")
                step(converges[-1], f"{step_cmd} converge {shlex.quote(recipe(p['name']))}", builds,
                     artifact_paths=["converge/*.squashfs"])
        # promote: the whole plan vetted at once, after every build and
        # check and both boot tests (and natively every converge step).
        # Natively it holds (--hold: world.<commit> published alone) for
        # the install test, which installs it by that tag: swctl installs
        # it on a bare VM (the world's kept packages), adds world, removes
        # it, each booted, then adds and removes world on the running
        # system; the installer installs native worlds.  A short limit, for
        # each boot's own is 3 minutes.  Then advance vets it and moves
        # the branch's tag: nothing of a half is vetted before all its
        # tests pass.
        promoters = []
        if plan["mode"] == "native":
            promoters.append(step("promote", step_cmd + " promote --hold" + tq, builds + checks + list(boots) + converges))
            step("install-test", step_cmd + " install-test", ["promote"], timeout_in_minutes=45,
                 artifact_paths=["install-test/*.fstab", "install-test/*.fstab.world", "install-test/*.sh",
                                 "install-test/*/*.log", "install-test/*/grub.cfg"])
            promoters.append(step("advance", step_cmd + " promote" + tq, ["install-test"]))
        else:
            promoters.append(step("promote", step_cmd + " promote" + tq, builds + checks + list(boots)))
        if os.environ.get("FLUFFY_CI_PROMOTE_QUEUE"):
            for s in promoters:
                s["agents"] = {"queue": os.environ["FLUFFY_CI_PROMOTE_QUEUE"]}
        # The native half: once the cross world is promoted (it pins it),
        # in this build, under its lock.
        if plan["mode"] == "cross":
            native_plan([step_key("cross-promote")])
    # JSON, a step a line.
    head = {"agents": {"queue": os.environ["FLUFFY_CI_QUEUE"]}} if os.environ.get("FLUFFY_CI_QUEUE") else {}
    print(json.dumps(head)[:-1] + (", " if head else "") + '"steps": [\n' +
          ",\n".join(json.dumps(s) for s in steps) + "\n]}")


if __name__ == "__main__":
    main(sys.argv[1:])
