#!/usr/bin/env python3
"""ci/pipeline.py PKG...: CI's build of PKGs as a Buildkite pipeline, in
JSON (which YAML includes), for `buildkite-agent pipeline upload`, from
`swctl plan PKG...`.

Each plan step becomes a Buildkite step, which ci/step runs:
  build-<pkg>   with the rows of the steps the plan's "in" names (their
                meta-data fstab:<pkg>)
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
import json
import os
import re
import sys

sys.dont_write_bytecode = True
sys.path.insert(0, os.path.dirname(os.path.realpath(__file__)))
import fluffyci.plan  # noqa: E402

BOOT_PKGS = ["linux", "grub", "init", "systemd", "util-linux"]


def shq(s):
    """s quoted for the shell, as bash's printf %q quotes a plain word."""
    if re.fullmatch(r"[A-Za-z0-9_./:=@%+,-]+", s):
        return s
    return "'" + s.replace("'", "'\\''") + "'"


def literal(s):
    """s with Buildkite's interpolation of $ escaped."""
    return s.replace("$", "$$")


def step_key(s):
    return re.sub(r"[^a-zA-Z0-9_-]", "_", s)


def main(targets):
    if not targets:
        sys.exit(f"Usage: {sys.argv[0]} <package...>")
    plan = fluffyci.plan.load(targets)
    targets = [t.rsplit("/", 1)[-1] for t in targets]
    # The build's FLUFFY and CROSS, for ci/step to pass on.
    env = ""
    if os.environ.get("FLUFFY"):
        env += "FLUFFY=" + shq(os.environ["FLUFFY"]) + " "
    if "CROSS" in os.environ:
        env += "CROSS=" + shq(os.environ["CROSS"]) + " "
    step_cmd = env + "ci/step"
    retry = {"automatic": [{"exit_status": -1, "limit": 2}]}
    steps = []

    def step(key, command, deps, **more):
        s = {"label": key, "key": step_key(key), "command": literal(command), "timeout_in_minutes": 720,
             **more, "retry": retry}
        if deps:
            s["depends_on"] = [step_key(d) for d in deps]
        steps.append(s)
        return s

    def key(ref):
        kind, pkg = ref.split(":", 1)
        return f"{kind}-{pkg}"

    def rows_key(ref):
        assert ref.startswith("build:") and ref.endswith(".out"), ref
        return "fstab:" + ref[len("build:"):-len(".out")]

    checks = []
    for s in plan["steps"]:
        p = shq(s["pkg"])
        if s["kind"] == "build":
            cmd = f"{step_cmd} build {p}" + "".join(" " + shq(rows_key(r)) for r in s["in"])
        elif s["kind"] == "check":
            cmd = f"{step_cmd} check {p}"
            checks.append(key(s["id"]))
        else:
            sys.exit(f"ci/pipeline.py: a step of a kind it doesn't know: {s['kind']}")
        step(key(s["id"]), cmd, [key(a) for a in s["after"]])

    tq = "".join(" " + shq(t) for t in targets)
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
