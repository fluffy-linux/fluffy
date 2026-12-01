"""ci/'s side of swbuild: its commands run (run), swbuild plan's and swbuild
status's records, read into dicts, and the rows: the fstab lines CI's
steps pass on (see ci/step), which a step writes into its root's fstab for
swbuild to build or check with."""
import os
import subprocess
import sys

from . import REPO

LISTS = {"targets", "build-needs", "needs", "mounts", "after"}


def run(*args):
    """swbuild ARGS, in the checkout; its failure, ci/'s."""
    r = subprocess.run([os.path.join(REPO, "swbuild"), *args], cwd=REPO)
    if r.returncode:
        sys.exit(r.returncode)


def records(*args, env=None):
    out = subprocess.run([os.path.join(REPO, "swbuild"), *args], cwd=REPO, stdout=subprocess.PIPE, text=True,
                         env={**os.environ, **(env or {})})
    if out.returncode:
        sys.exit(out.returncode)
    for line in out.stdout.splitlines():
        kind, *fields = line.split("\t")
        yield kind, fields


def fields(fs):
    return dict(f.split("=", 1) for f in fs)


def load(targets):
    """{"mode", "targets", "packages": [...], "steps": [...]} of
    `swbuild plan TARGET...` (recipe files' paths: the plan's targets are
    their packages' names); each package or step a dict of its fields
    (lists as lists, check as a bool), with its name or id as "name" or
    "id"."""
    plan = {"packages": [], "steps": []}
    for kind, fs in records("plan", *targets):
        rec = {k: ([] if v == "-" else v.split(",")) if k in LISTS else v for k, v in fields(fs[1:]).items()}
        if kind == "plan":
            plan.update(rec)
        elif kind == "pkg":
            plan["packages"].append({"name": fs[0], **rec, "check": rec["check"] == "1"})
        else:
            plan["steps"].append({"id": fs[0], **rec})
    return plan


def status(targets, fstab=None):
    """[{"name", "file", "check", "needs", "recipe", "image", "state",
    "line"}] of `swbuild status TARGET...` (recipe files' paths; run as
    root), in plan order, with FSTAB=fstab when given: check a bool, needs
    a list, - as None."""
    out = []
    for name, fs in records("status", *targets, env={"FSTAB": fstab} if fstab else None):
        rec = {k: None if v == "-" else v for k, v in fields(fs).items()}
        rec.update(name=name, check=rec["check"] == "1", needs=rec["needs"].split(",") if rec["needs"] else [])
        out.append(rec)
    return out


def rows(path):
    """The rows in the file path, sorted, each once, as swbuild's lines are
    compared (LC_ALL=C sort -u)."""
    with open(path, encoding="utf-8") as f:
        return sorted({line for line in f.read().split("\n") if line.strip()}, key=lambda l: l.encode())


def write_fstab(path, lines):
    """lines as the fstab path, replacing it whole (see ci/step)."""
    os.makedirs(os.path.dirname(path), exist_ok=True)
    with open(path + ".new", "w", encoding="utf-8") as f:
        f.write("".join(line + "\n" for line in lines))
    os.chmod(path + ".new", 0o644)
    os.replace(path + ".new", path)

