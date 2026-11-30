#!/usr/bin/env python3
"""ci/pipeline.py PKG...: CI's build of PKGs as a Buildkite pipeline, for
`buildkite-agent pipeline upload`, from `swctl plan --json PKG...`.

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
import subprocess
import sys

BOOT_PKGS = ["linux", "grub", "init", "systemd", "util-linux"]
REPO = os.path.dirname(os.path.dirname(os.path.realpath(__file__)))


def shq(s):
    """s quoted for the shell, as bash's printf %q quotes a plain word."""
    if re.fullmatch(r"[A-Za-z0-9_./:=@%+,-]+", s):
        return s
    return "'" + s.replace("'", "'\\''") + "'"


def yaml_str(s):
    """s as a YAML single-quoted string; Buildkite interpolates $."""
    return "'" + s.replace("$", "$$").replace("'", "''") + "'"


def step_key(s):
    return re.sub(r"[^a-zA-Z0-9_-]", "_", s)


def main(targets):
    if not targets:
        sys.exit(f"Usage: {sys.argv[0]} <package...>")
    plan = json.loads(subprocess.run([os.path.join(REPO, "swctl"), "plan", "--json", *targets],
                                     cwd=REPO, check=True, stdout=subprocess.PIPE).stdout)
    targets = [t.rsplit("/", 1)[-1] for t in targets]
    # The build's FLUFFY and CROSS, for ci/step to pass on.
    env = ""
    if os.environ.get("FLUFFY"):
        env += "FLUFFY=" + shq(os.environ["FLUFFY"]) + " "
    if "CROSS" in os.environ:
        env += "CROSS=" + shq(os.environ["CROSS"]) + " "
    step_cmd = env + "ci/step"
    out = []

    def step(label, key, command, deps):
        out.append(f"  - label: {yaml_str(label)}")
        out.append(f"    key: {yaml_str(step_key(key))}")
        out.append(f"    command: {yaml_str(command)}")
        out.append("    timeout_in_minutes: 720")
        out.append("    retry:\n      automatic:\n        - exit_status: -1\n          limit: 2")
        if deps:
            out.append("    depends_on:")
            out.extend(f"      - {yaml_str(step_key(d))}" for d in deps)

    def key(ref):
        kind, pkg = ref.split(":", 1)
        return f"{kind}-{pkg}"

    def rows_key(ref):
        assert ref.startswith("build:") and ref.endswith(".out"), ref
        return "fstab:" + ref[len("build:"):-len(".out")]

    if os.environ.get("FLUFFY_CI_QUEUE"):
        out.append("agents:")
        out.append(f"  queue: {yaml_str(os.environ['FLUFFY_CI_QUEUE'])}")
    out.append("steps:")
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
        step(key(s["id"]), key(s["id"]), cmd, [key(a) for a in s["after"]])

    tq = "".join(" " + shq(t) for t in targets)
    have = {p["name"] for p in plan["packages"]}
    boots = all(p in have for p in BOOT_PKGS)
    if boots:
        # A short limit, so that a wedged boot cannot hold an agent
        # (boot-test.sh's own limit for the boot is 3 minutes).
        out.append(f"  - label: {yaml_str('boot-test')}")
        out.append(f"    key: {yaml_str('boot-test')}")
        out.append(f"    command: {yaml_str(step_cmd + ' boot-test' + tq)}")
        out.append("    timeout_in_minutes: 15")
        out.append("    artifact_paths:")
        out.extend(f"      - {yaml_str(a)}" for a in
                   ["boot-test/*.log", "boot-test/grub.cfg*", "boot-test/boot-analyze.txt", "boot-test/boot-plot.svg"])
        out.append("    retry:\n      automatic:\n        - exit_status: -1\n          limit: 2")
        out.append("    depends_on:")
        out.extend(f"      - {yaml_str(step_key('build-' + t))}" for t in targets)
    # promote: the whole plan vetted at once, after every check, the boot
    # test and the targets' builds.
    deps = checks + ["build-" + t for t in targets] + (["boot-test"] if boots else [])
    step("promote", "promote", step_cmd + " promote" + tq, deps)
    if os.environ.get("FLUFFY_CI_PROMOTE_QUEUE"):
        out.append("    agents:")
        out.append(f"      queue: {yaml_str(os.environ['FLUFFY_CI_PROMOTE_QUEUE'])}")
    print("\n".join(out))


if __name__ == "__main__":
    main(sys.argv[1:])
