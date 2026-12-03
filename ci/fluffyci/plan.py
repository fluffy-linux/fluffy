"""swbuild plan's records, read into dicts."""
import os
import subprocess
import sys

from . import REPO, fatal

LISTS = {"targets", "mounts", "after"}


def start(targets):
    """The checkout's `swbuild plan TARGET...` started, from the caller's
    directory, as swbuild reads a recipe's path, for load to read: it reads
    only the recipes, so it can run beside another swbuild."""
    return subprocess.Popen([os.path.join(REPO, "swbuild"), "plan", *targets],
                            stdout=subprocess.PIPE, text=True)


def records(proc):
    out, _ = proc.communicate()
    if proc.returncode:
        sys.exit(proc.returncode)
    for line in out.splitlines():
        kind, *fields = line.split("\t")
        yield kind, fields


def fields(fs):
    return dict(f.split("=", 1) for f in fs)


def load(targets, proc=None):
    """{"mode", "targets", "packages": [...], "steps": [...]} of
    `swbuild plan TARGET...` (recipe files' paths: the plan's targets are
    their packages' names), or of proc, start's of them; each package or
    step a dict of its fields (lists as lists, check as a bool), with its
    name or id as "name" or "id"."""
    plan = {"packages": [], "steps": []}
    for kind, fs in records(proc or start(targets)):
        rec = {k: ([] if v == "-" else v.split(",")) if k in LISTS else v for k, v in fields(fs[1:]).items()}
        if kind == "plan":
            if fs[0] != "1":
                fatal(f"plan: format {fs[0]}, not 1: a swbuild this ci/ can't read")
            plan.update(rec)
        elif kind == "pkg":
            plan["packages"].append({"name": fs[0], **rec, "check": rec["check"] == "1"})
        elif kind == "step":
            plan["steps"].append({"id": fs[0], **rec})
        else:
            fatal(f"plan: a record of a kind ci/ doesn't know: {kind}")
    return plan

