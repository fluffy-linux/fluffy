"""swbuild plan's records, read into dicts."""
import os
import subprocess
import sys

from . import REPO, fatal

LISTS = {"targets", "mounts", "after", "from", "checks"}


def start(targets, worlds=()):
    """The checkout's `swbuild plan [WORLDS] TARGET...` started, from the
    caller's directory, as swbuild reads a recipe's path, for load to
    read: it reads only the recipes (and, natively, WORLDS: --native-1
    FSTAB --cross FSTAB, the build's pinned worlds), so it can run beside
    another swbuild."""
    return subprocess.Popen([os.path.join(REPO, "swbuild"), "plan", *worlds, *targets],
                            stdout=subprocess.PIPE, text=True)


def records(text):
    for line in text.splitlines():
        kind, *fields = line.split("\t")
        yield kind, fields


def fields(fs):
    return dict(f.split("=", 1) for f in fs)


def load(targets, proc=None, worlds=()):
    """The plan (parse) of `swbuild plan [WORLDS] TARGET...` (recipe
    files' paths: the plan's targets are their packages' names), or of
    proc, start's of them."""
    proc = proc or start(targets, worlds)
    out, _ = proc.communicate()
    if proc.returncode:
        sys.exit(proc.returncode)
    return parse(out)


def read(path):
    """The plan (parse) in the file path, swbuild plan's output."""
    with open(path) as f:
        return parse(f.read())


def parse(text):
    """{"mode", "targets", "packages": [...], "steps": [...]} of swbuild
    plan's records, text; each package or step a dict of its fields (lists
    as lists, check as a bool), with its name or id as "name" or "id"."""
    plan = {"packages": [], "steps": []}
    for kind, fs in records(text):
        rec = {k: ([] if v == "-" else v.split(",")) if k in LISTS else v for k, v in fields(fs[1:]).items()}
        if kind == "plan":
            if fs[0] != "1":
                fatal(f"plan: format {fs[0]}, not 1: a swbuild this ci/ can't read")
            plan.update(rec)
        elif kind == "pkg":
            if "keep" in rec:
                fatal(f"plan: {fs[0]} has keep=: a package is kept by its fstab line (X-fluffy.keep), never by the plan")
            plan["packages"].append({"name": fs[0], **rec, "check": rec["check"] == "1"})
        elif kind == "step":
            plan["steps"].append({"id": fs[0], **rec})
        else:
            fatal(f"plan: a record of a kind ci/ doesn't know: {kind}")
    return plan


def world_args(args):
    """args with its leading --native-1 FSTAB and --cross FSTAB taken off:
    (those, as swbuild takes them, the rest)."""
    worlds = []
    while args[:1] in (["--native-1"], ["--cross"]):
        if len(args) < 2:
            fatal(f"{args[0]} takes a file")
        worlds, args = worlds + args[:2], args[2:]
    return worlds, args


def after(plan):
    """{package: the packages its build step waits for}: its build's
    after= (cross, all it mounts; natively, rule (2)'s alone)."""
    return {s["pkg"]: [a.split(":", 1)[1] for a in s["after"]] for s in plan["steps"] if s["kind"] == "build"}
