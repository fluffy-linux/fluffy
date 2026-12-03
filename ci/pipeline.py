#!/usr/bin/env python3
"""ci/pipeline.py --cover FILE RECIPE...: CI's build of the packages of
RECIPEs (recipe files' paths, as swbuild takes them, all in one
directory) as a Buildkite pipeline, in JSON (which YAML includes), for
`buildkite-agent pipeline upload`, from `swbuild plan RECIPE...`; and
into FILE the build's cover, which the plan step stores as the build's
meta-data cover: a line per package, "PKG [DEP...]", the build steps
whose rows cover what build-PKG mounts (see cover).

Each plan step becomes a Buildkite step, which ci/step runs, given the
recipe of its package (in the targets' directory, as swbuild finds it):
  build-<pkg>   with the rows of the build steps its line of the cover
                names
  check-<pkg>   after build-<pkg>
then CI's own policy, which the plan doesn't carry:
  boot-test     when the plan holds what a system boots (BOOT_PKGS), once
                the targets are built: their images booted under KVM
  promote       after every check, the boot test and the targets' builds:
                the whole plan vetted at once, and the world's manifest
                published (a commit is all or nothing)
A step whose agent is lost is retried.

Environment: FLUFFY and CROSS, passed on to every step;
FLUFFY_CI_QUEUE, the queue of every step; FLUFFY_CI_PROMOTE_QUEUE, the
queue of promote alone, whose agents hold the world's signing key.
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

BOOT_PKGS = ["linux", "grub", "init", "systemd", "util-linux"]


def literal(s):
    """s with Buildkite's interpolation of $ escaped."""
    return s.replace("$", "$$")


def step_key(s):
    return re.sub(r"[^a-zA-Z0-9_-]", "_", s)


def cover(plan):
    """For each package, the fewest build steps whose rows cover what its
    build mounts: build-Q's rows (its out) are those of Q's whole plan, Q
    and what it mounts (swbuild plan's mounts), with their plans; so,
    biggest plan first (then by name), each not covered yet."""
    pkgs = {p["name"]: p for p in plan["packages"]}

    @functools.cache
    def plan_of(p):
        return frozenset({p}).union(*(plan_of(d) for d in pkgs[p]["mounts"]))

    out = {}
    for name, p in pkgs.items():
        covered, out[name] = set(), []
        for d in sorted(p["mounts"], key=lambda d: (-len(plan_of(d)), d)):
            if d not in covered:
                out[name].append(d)
                covered |= plan_of(d)
    return out


def main(args):
    if len(args) < 3 or args[0] != "--cover":
        fatal(f"Usage: {sys.argv[0]} --cover FILE <recipe...>")
    cover_file, recipes = args[1], args[2:]
    if len({os.path.dirname(r) for r in recipes}) != 1:
        fatal(f"{sys.argv[0]}: the recipes are not all in one directory")
    plan = fluffyci.plan.load(recipes)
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
    # 51-57 minutes on gha's runners (builds 141, 143), so a step at twice
    # that is wedged (build 143's check-tcl hung in socket.test for hours).
    # A job that times out ends with exit status -1, as one whose agent was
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

    checks, rows_from = [], cover(plan)
    with open(cover_file, "w") as f:
        f.writelines(" ".join([p["name"], *rows_from[p["name"]]]) + "\n" for p in plan["packages"])
    for s in plan["steps"]:
        p = shlex.quote(recipe(s["pkg"]))
        if s["kind"] == "build":
            cmd = f"{step_cmd} build {p}"
        elif s["kind"] == "check":
            cmd = f"{step_cmd} check {p}"
            checks.append(key(s["id"]))
        else:
            fatal(f"ci/pipeline.py: a step of a kind it doesn't know: {s['kind']}")
        step(key(s["id"]), cmd, [key(a) for a in s["after"]])

    tq = "".join(" " + shlex.quote(r) for r in recipes)
    have = {p["name"] for p in plan["packages"]}
    boots = all(p in have for p in BOOT_PKGS)
    if boots:
        # A short limit, so that a wedged boot cannot hold an agent
        # (boot-test.sh's own limit for the boot is 3 minutes).
        step("boot-test", step_cmd + " boot-test" + tq, ["build-" + t for t in targets], timeout_in_minutes=15,
             artifact_paths=["boot-test/*.log", "boot-test/grub.cfg*", "boot-test/boot-analyze.txt",
                             "boot-test/boot-plot.svg"])
    # promote: the whole plan vetted at once, after every check, the boot
    # test and the targets' builds.
    promote = step("promote", step_cmd + " promote" + tq,
                   checks + ["build-" + t for t in targets] + (["boot-test"] if boots else []))
    if os.environ.get("FLUFFY_CI_PROMOTE_QUEUE"):
        promote["agents"] = {"queue": os.environ["FLUFFY_CI_PROMOTE_QUEUE"]}
    # JSON, a step a line.
    head = {"agents": {"queue": os.environ["FLUFFY_CI_QUEUE"]}} if os.environ.get("FLUFFY_CI_QUEUE") else {}
    print(json.dumps(head)[:-1] + (", " if head else "") + '"steps": [\n' +
          ",\n".join(json.dumps(s) for s in steps) + "\n]}")


if __name__ == "__main__":
    main(sys.argv[1:])
