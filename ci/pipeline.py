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
  install-test  once promote has passed: swctl installs the world on a
                bare VM, adds world and removes it, each booted
and, for a cross world, when FLUFFY_CI_NATIVE names a pipeline:
  native        once promote has passed, that pipeline's build of the
                same commit and branch, not waited for: a build without
                CROSS is native (cross is kept to prove the bootstrap),
                and .buildkite/pipeline.yml runs its native steps, with a
                gate of their own, in a build a trigger started
A step whose agent is lost is retried.

With FLUFFY_VERIFY=1, a verify build of a commit already promoted: its
build steps alone, none waiting for another (each builds its package
again from the commit's own world, ci/worlds.py own, and compares the
image with the one vetted: ci/cache.py), keeping the image that differs
as an artifact (verify/); no check, boot test or promote.  A cross
verify build starts the native one at once, FLUFFY_VERIFY with it.

Environment: FLUFFY and CROSS, passed on to every step; FLUFFY_VERIFY;
FLUFFY_CI_QUEUE, the queue of every step; FLUFFY_CI_PROMOTE_QUEUE, the
queue of promote alone, whose agents hold the world's signing key;
FLUFFY_CI_NATIVE, the pipeline of the native build.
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

    # The build's FLUFFY and CROSS, for ci/step to pass on.
    env = ""
    if os.environ.get("FLUFFY"):
        env += "FLUFFY=" + shlex.quote(os.environ["FLUFFY"]) + " "
    if "CROSS" in os.environ:
        env += "CROSS=" + shlex.quote(os.environ["CROSS"]) + " "
    step_cmd = env + "ci/step"
    # A step builds or checks one package: the slowest, check-gcc, takes
    # about an hour on gha's runners, so a step at twice that is wedged.  A
    # job that times out ends with exit status -1, as one whose agent was
    # lost does, and both are retried.
    retry = {"automatic": [{"exit_status": -1, "limit": 2}]}
    steps = []

    def step(key, command, deps, **more):
        s = {"label": key, "key": step_key(key), "command": literal(command), "timeout_in_minutes": 120,
             **more, "retry": retry}
        if deps:
            s["depends_on"] = [step_key(d) for d in deps]
        steps.append(s)
        return s

    def key(ref):
        kind, pkg = ref.split(":", 1)
        return f"{kind}-{pkg}"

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

    tq = "".join(" " + shlex.quote(r) for r in recipes)
    if verify and plan["mode"] == "cross" and os.environ.get("FLUFFY_CI_NATIVE"):
        steps.append({"label": "native verify", "key": "native", "trigger": os.environ["FLUFFY_CI_NATIVE"],
                      "async": True,
                      "build": {"commit": "${BUILDKITE_COMMIT}", "branch": "${BUILDKITE_BRANCH}",
                                "env": {"FLUFFY_VERIFY": "1"}}})
    elif not verify and targets == ["world"]:
        # After every build, whose rows it boots (natively, world's own
        # build need not come last).  A short limit, so that a wedged boot
        # cannot hold an agent (boot-test.sh's own limit for the boot is
        # 3 minutes).
        # Twice, the same steps on two sets: world, and the packages kept
        # from the start (KEEP=system), the least a system boots with.
        # Both must reach login: and systemd's running state; world's also
        # sends systemd-analyze's report (--analyze: a script that needs
        # bash, coreutils and gzip, which the least system needn't have).
        kept = [recipe(p["name"]) for p in plan["packages"] if p["keep"] == "system"]
        if not kept:
            fatal("ci/pipeline.py: no package is kept (KEEP=system): nothing to boot the least system with")
        boots = {"boot-test": " --analyze" + tq, "boot-test-system": "".join(" " + shlex.quote(r) for r in kept)}
        for label, args in boots.items():
            step(label, step_cmd + " boot-test" + args, builds, timeout_in_minutes=15,
                 artifact_paths=["boot-test/*.log", "boot-test/grub.cfg*", "boot-test/boot-analyze.txt",
                                 "boot-test/boot-plot.svg"])
        # promote: the whole plan vetted at once, after every build and
        # check and both boot tests.
        promote = step("promote", step_cmd + " promote" + tq, builds + checks + list(boots))
        # install-test: once a native world is promoted, swctl installs it
        # on a bare VM (the world's kept packages), adds world, removes it,
        # each booted, then adds and removes world on the running system;
        # the installer installs native worlds.  A short limit, for each
        # boot's own is 3 minutes.
        if plan["mode"] == "native":
            step("install-test", step_cmd + " install-test", ["promote"], timeout_in_minutes=45,
                 artifact_paths=["install-test/*.fstab", "install-test/*.sh", "install-test/*/*.log",
                                 "install-test/*/grub.cfg"])
        if os.environ.get("FLUFFY_CI_PROMOTE_QUEUE"):
            promote["agents"] = {"queue": os.environ["FLUFFY_CI_PROMOTE_QUEUE"]}
        # The native build: after the cross world is promoted, never
        # beside it; its own build, with its own gate, not waited for.
        if plan["mode"] == "cross" and os.environ.get("FLUFFY_CI_NATIVE"):
            steps.append({"label": "native", "key": "native", "trigger": os.environ["FLUFFY_CI_NATIVE"],
                          "async": True, "depends_on": ["promote"],
                          "build": {"commit": "${BUILDKITE_COMMIT}", "branch": "${BUILDKITE_BRANCH}"}})
    # JSON, a step a line.
    head = {"agents": {"queue": os.environ["FLUFFY_CI_QUEUE"]}} if os.environ.get("FLUFFY_CI_QUEUE") else {}
    print(json.dumps(head)[:-1] + (", " if head else "") + '"steps": [\n' +
          ",\n".join(json.dumps(s) for s in steps) + "\n]}")


if __name__ == "__main__":
    main(sys.argv[1:])
