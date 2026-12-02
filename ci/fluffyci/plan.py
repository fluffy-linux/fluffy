"""ci/'s side of swbuild: its commands run (run), and swbuild plan's
records, read into dicts."""
import os
import subprocess
import sys

from . import REPO

LISTS = {"targets", "build-needs", "needs", "mounts", "after"}


def run(*args, env=None):
    """swbuild ARGS, in the checkout, with env's variables too; its
    failure, ci/'s."""
    r = subprocess.run([os.path.join(REPO, "swbuild"), *args], cwd=REPO, env={**os.environ, **(env or {})})
    if r.returncode:
        sys.exit(r.returncode)


def start(targets):
    """`swbuild plan TARGET...` started, for load to read: it reads only
    the recipes, so it can run beside another swbuild."""
    return subprocess.Popen([os.path.join(REPO, "swbuild"), "plan", *targets], cwd=REPO,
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
            plan.update(rec)
        elif kind == "pkg":
            plan["packages"].append({"name": fs[0], **rec, "check": rec["check"] == "1"})
        else:
            plan["steps"].append({"id": fs[0], **rec})
    return plan

