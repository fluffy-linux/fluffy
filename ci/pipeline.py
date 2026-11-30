#!/usr/bin/env python3
"""ci/pipeline.py PKG...: CI's build of PKGs as a Buildkite pipeline, for
`buildkite-agent pipeline upload`, from `swctl plan --json PKG...`.

Each plan step becomes a Buildkite step:
  build-<pkg>   swctl build --defer-check, with the rows of the steps the
                plan's "in" names, its own rows stored as fstab:<pkg>
  check-<pkg>   swctl check, with build-<pkg>'s rows
then CI's own policy, which the plan doesn't carry:
  boot-test     when the plan holds what a system boots (BOOT_PKGS): the
                targets' images restored from their rows and booted under
                KVM (boot-test.sh), its log and plot as artifacts
  promote       after every check, the boot test and the targets' builds:
                the whole plan vetted at once, and the world's manifest
                published (a commit is all or nothing)

Environment: FLUFFY and CROSS, passed on to every step's commands;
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
    env = ""
    if os.environ.get("FLUFFY"):
        env += " FLUFFY=" + shq(os.environ["FLUFFY"])
    if "CROSS" in os.environ:
        env += " CROSS=" + shq(os.environ["CROSS"])
    # The agent's own variables that sudo would drop, kept with
    # --preserve-env (passed only when set): BUILDKITE, so swctl and
    # bootstrap.sh log in Buildkite's sections, and the binary cache's.
    keep = "BUILDKITE"
    cache_keep = ",FLUFFY_CACHE_REGISTRY,FLUFFY_CACHE_TOKEN_FILE,BUILDKITE_BUILD_ID"
    # A step can land on a fresh agent: bootstrap its root first
    # (bootstrap.sh does only what is not done yet).
    boot = f"sudo --preserve-env={keep}{env} ./bootstrap.sh && "
    swctl = f"sudo --preserve-env={keep}{cache_keep}{env} ./swctl"
    # A step's rows: a directory, removed when the step ends; the gets at
    # once, each to its own file (xargs fails if one does).  The agent's
    # job token stays out here: swctl only reads and writes the files.
    mkrows = 'rows="$(mktemp -d)" && trap \'rm -rf "$rows"\' EXIT && '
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
            cmd = mkrows + 'touch "$rows/in" && '
            if s["in"]:
                gets = " ".join(shq(rows_key(r)) for r in s["in"])
                cmd += (f'printf "%s\\n" {gets} | xargs -P 8 -I {{}} sh -c \'buildkite-agent meta-data get "$1" > "$2/$1"\' _ {{}} "$rows" && '
                        'cat "$rows"/fstab:* > "$rows/in" && ')
            cmd += (f'{boot}{swctl} build --defer-check --rows "$rows" {p} && '
                    f'buildkite-agent meta-data set {shq("fstab:" + s["pkg"])} < "$rows/out"')
        elif s["kind"] == "check":
            cmd = (mkrows + f'buildkite-agent meta-data get {shq(rows_key(s["in"][0]))} > "$rows/in" && '
                   f'{boot}{swctl} check --rows "$rows" {p}')
            checks.append(key(s["id"]))
        else:
            sys.exit(f"ci/pipeline.py: a step of a kind it doesn't know: {s['kind']}")
        step(key(s["id"]), key(s["id"]), cmd, [key(a) for a in s["after"]])

    tq = "".join(" " + shq(t) for t in targets)
    get_targets = "".join(f'buildkite-agent meta-data get {shq("fstab:" + t)} >> "$rows/in" && ' for t in targets)
    have = {p["name"] for p in plan["packages"]}
    boots = all(p in have for p in BOOT_PKGS)
    if boots:
        # A short limit, so that a wedged boot cannot hold an agent
        # (boot-test.sh's own limit for the boot is 3 minutes).  The
        # images come from the cache only, from the targets' rows, all at
        # once: swctl build then finds them up to date.  boot-test.sh
        # writes an annotation (the result, systemd-analyze's times and
        # plot), which the agent posts, pass or fail; Buildkite runs the
        # command under bash -e, so the status is caught with ||.
        reg = f"sudo --preserve-env={keep},FLUFFY_CACHE_REGISTRY{env} ./swctl"
        cmd = ('rc=0; rows="$(mktemp -d)"; trap \'rm -rf "$rows"\' EXIT; ' + get_targets + boot +
               f'{reg} restore --rows "$rows"{tq} && {reg} build{tq} && '
               f'sudo --preserve-env={keep}{env} ./boot-test.sh --out boot-test || rc=$?; '
               'if test -s boot-test/annotation.md; then buildkite-agent annotate --context boot-test '
               '--style "$(cat boot-test/annotation-style)" < boot-test/annotation.md || true; fi; exit $rc')
        out.append(f"  - label: {yaml_str('boot-test')}")
        out.append(f"    key: {yaml_str('boot-test')}")
        out.append(f"    command: {yaml_str(cmd)}")
        out.append("    timeout_in_minutes: 15")
        out.append("    artifact_paths:")
        out.extend(f"      - {yaml_str(a)}" for a in
                   ["boot-test/*.log", "boot-test/grub.cfg*", "boot-test/boot-analyze.txt", "boot-test/boot-plot.svg"])
        out.append("    retry:\n      automatic:\n        - exit_status: -1\n          limit: 2")
        out.append("    depends_on:")
        out.extend(f"      - {yaml_str(step_key('build-' + t))}" for t in targets)
    # promote: the whole plan vetted at once, from the targets' rows, after
    # every check, the boot test and the targets' builds; with the build's
    # branch and commit, for the world's manifest, and the key it is
    # signed with (FLUFFY_WORLD_KEY_FILE, which only promote is given).
    deps = checks + ["build-" + t for t in targets] + (["boot-test"] if boots else [])
    step("promote", "promote",
         mkrows + 'touch "$rows/in" && ' + get_targets + boot +
         f'sudo --preserve-env={keep}{cache_keep},BUILDKITE_BRANCH,BUILDKITE_COMMIT,BUILDKITE_PULL_REQUEST,FLUFFY_WORLD_KEY_FILE{env} '
         f'python3 -I ci/promote.py --rows "$rows"{tq}', deps)
    if os.environ.get("FLUFFY_CI_PROMOTE_QUEUE"):
        out.append("    agents:")
        out.append(f"      queue: {yaml_str(os.environ['FLUFFY_CI_PROMOTE_QUEUE'])}")
    print("\n".join(out))


if __name__ == "__main__":
    main(sys.argv[1:])
