"""swctl plan's records (see swctl's cmd_plan), read into dicts."""
import os
import subprocess
import sys

REPO = os.path.dirname(os.path.dirname(os.path.dirname(os.path.realpath(__file__))))
LISTS = {"targets", "build-needs", "needs", "mounts", "after", "in"}


def load(targets, rows=None):
    """{"mode", "targets", "packages": [...], "steps": [...]} of
    `swctl plan [--rows ROWS] TARGET...`; each package or step a dict of its
    fields (lists as lists, check as a bool, recipe, image and row None
    when the plan doesn't give them), with its name or id as "name" or
    "id"."""
    out = subprocess.run([os.path.join(REPO, "swctl"), "plan", *(["--rows", rows] if rows else []), *targets],
                         cwd=REPO, stdout=subprocess.PIPE, text=True)
    if out.returncode:
        sys.exit(out.returncode)
    plan = {"packages": [], "steps": []}
    for line in out.stdout.splitlines():
        kind, name, *fields = line.split("\t")
        rec = {"recipe": None, "image": None, "row": None} if kind == "pkg" else {}
        for f in fields:
            k, v = f.split("=", 1)
            rec[k] = ([] if v == "-" else v.split(",")) if k in LISTS else v
        if kind == "plan":
            plan.update(rec)
        elif kind == "pkg":
            plan["packages"].append({"name": name, **rec, "check": rec["check"] == "1"})
        else:
            plan["steps"].append({"id": name, **rec})
    return plan
