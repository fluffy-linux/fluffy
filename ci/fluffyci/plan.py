"""swbuild plan's records, read into dicts."""
import os
import subprocess
import sys

from . import REPO, fatal

LISTS = {"targets", "mounts", "after", "from", "checks"}


def records(text):
    for line in text.splitlines():
        kind, *fields = line.split("\t")
        yield kind, fields


def fields(fs):
    return dict(f.split("=", 1) for f in fs)


def load(targets, worlds=()):
    """The plan (parse) of the checkout's `swbuild plan [WORLDS]
    TARGET...`, run from the caller's directory, as swbuild reads a
    recipe's path (TARGETs, recipe files' paths: the plan's targets are
    their packages' names; natively, WORLDS: --native-1 FSTAB --cross
    FSTAB, the build's pinned worlds)."""
    r = subprocess.run(["bash", os.path.join(REPO, "swbuild"), "plan", *worlds, *targets], stdout=subprocess.PIPE, text=True)
    if r.returncode:
        sys.exit(r.returncode)
    return parse(r.stdout)


def read(path):
    """The plan (parse) in the file path, swbuild plan's output."""
    with open(path) as f:
        return parse(f.read())


def parse(text):
    """{"mode", "targets", "packages": [...], "steps": [...]} of swbuild
    plan's records, text; each package or step a dict of its fields (lists
    as lists, check as a bool), with its name or id as "name" or "id"; a
    part's package with "part-of", its recipe's package."""
    plan = {"packages": [], "steps": []}
    for kind, fs in records(text):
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


def world_args(args):
    """args with its leading --native-1 FSTAB (or converge's --round-1
    FSTAB) and --cross FSTAB, or --tools FSTAB (a platform's that no
    machine runs), taken off: (those, as swbuild takes them, the rest)."""
    worlds = []
    while args[:1] in (["--native-1"], ["--round-1"], ["--cross"], ["--tools"]):
        if len(args) < 2:
            fatal(f"{args[0]} takes a file")
        worlds, args = worlds + args[:2], args[2:]
    return worlds, args


def after(plan):
    """{recipe: the recipes its build step waits for}: its build's after=
    (cross, the recipes of all it mounts; natively, those it mounts from
    this build).
    A recipe's package is named as the recipe is."""
    return {s["pkg"]: [a.split(":", 1)[1] for a in s["after"]] for s in plan["steps"] if s["kind"] == "build"}


def from_cross(plan):
    """The mount points a native plan's builds take from the cross world,
    MOUNT:cross each (its packages' from=), once each, sorted."""
    return sorted({f for p in plan["packages"] for f in p.get("from", []) if f.split(":", 1)[1:] == ["cross"]})


def recipe_of(plan):
    """{package: its recipe's package}: a part's (part-of), and a recipe's
    own package, itself (PARTS: one recipe, several packages, built by its
    recipe's steps)."""
    return {p["name"]: p.get("part-of", p["name"]) for p in plan["packages"]}


def packages_of(plan):
    """{recipe: its packages}, its own then its parts', in plan order."""
    out = {}
    for p in plan["packages"]:
        out.setdefault(p.get("part-of", p["name"]), []).append(p["name"])
    return out
