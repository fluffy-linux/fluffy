#!/usr/bin/env python3
"""rows.py OUT FSTAB...: the lines of the FSTABs (CI's rows: the
fstab:<pkg> meta-data, a package's own line each; a root's fstab; a world
manifest), each once, sorted by its image's file, as the fstab OUT,
replaced whole, with no comment: so that a step's rows are the same
whatever order they came in.  Through libmount (fluffyci.fstab), as every
fstab ci/ reads and writes.  Two different lines of one image are fatal.

rows.py --world OUT FSTAB...: as OUT FSTAB..., headed by this world
format's first line ("# fluffy-world N", fluffyci.world.FORMAT): a
seeded build's native-1, the seed's world, which swbuild and libfluffy
take only of the current format (a file with no such line is format -1:
"not taken, as at bootstrap", build 356's seeded plan).

rows.py --split FSTAB DIR PKG...: each PKG's line in FSTAB (the one
naming its image: fluffyci.fstab.by_package) as the fstab DIR/PKG,
alone: the row CI stores for it.

rows.py --over OUT BASE FSTAB...: BASE's lines, but each package's line
in the FSTABs (by_package) in place of BASE's, as merged lines are (a
converge-build step's: the round before's world, but this round's rows
of the cross ancestors its build mounts).

rows.py --of PLAN PKG...: the packages whose lines PKGs' builds take,
printed a line each: every package of the recipes each build step waits
for in PLAN (swbuild plan's records in a file: its after=), and of what
those wait for, all the way down (cross, all they mount; natively, what
they mount from this build: the cross ancestors', rule (2)'s, the build
tool's), PKGs' own left out.  rows.py --own PLAN PKG: PKG's recipe's
packages, its own and its parts' (PARTS), a line each: what its build
step makes.  rows.py --every PLAN: every package of PLAN, a line each.
rows.py --from-cross PLAN: the mount points PLAN's builds take from the
cross world, MOUNT:cross, a line each (fluffyci.plan.from_cross)."""
import os
import sys

# (-I leaves the script's directory off sys.path.)
sys.path.insert(0, os.path.dirname(os.path.realpath(__file__)))
from fluffyci import fatal, fstab, plan, world  # noqa: E402


def merge(out, paths, rows=(), intro=""):
    """The lines of the fstabs paths, and rows, each once, as out, after
    intro."""
    by_file = {}
    for path, row in [(p, r) for p in paths for r in fstab.lines(p)] + [("", r) for r in rows]:
        if by_file.setdefault(row["source"], row) != row:
            fatal(f"rows: two lines of {row['source']} ({path or 'over'})")
    fstab.write(out, [by_file[s] for s in sorted(by_file)], intro)


def over(out, base, paths):
    new = {}
    for path in paths:
        new.update(fstab.by_package(path))
    old = fstab.by_package(base)
    gone = [old[p] for p in new if p in old]
    merge(out, [], [r for r in fstab.lines(base) if r not in gone] + list(new.values()))


def split(lines, d, pkgs):
    own = fstab.by_package(lines)
    for p in pkgs:
        if p not in own:
            fatal(f"rows: {lines} has no line of {p}'s image")
        fstab.write(os.path.join(d, p), [own[p]])


def of(plan_file, pkgs):
    the_plan = plan.read(plan_file)
    after, packages = plan.after(the_plan), plan.packages_of(the_plan)
    seen, todo = set(), list(pkgs)
    for p in pkgs:
        if p not in after:
            fatal(f"rows: no package {p} in {plan_file}")
    while todo:
        for d in after[todo.pop()]:
            if d not in seen:
                seen.add(d)
                todo.append(d)
    rows = {q for d in seen - set(pkgs) for q in packages[d]}
    print("".join(p + "\n" for p in sorted(rows)), end="")


def own(plan_file, pkg):
    packages = plan.packages_of(plan.read(plan_file))
    if pkg not in packages:
        fatal(f"rows: no recipe {pkg} in {plan_file}")
    print("".join(p + "\n" for p in packages[pkg]), end="")


def main(args):
    usage = (f"Usage: {sys.argv[0]} OUT FSTAB... | --world OUT FSTAB... | --split FSTAB DIR PKG... "
             "| --over OUT BASE FSTAB... "
             "| --of PLAN PKG... | --own PLAN PKG | --every PLAN | --from-cross PLAN")
    if args[:1] == ["--world"] and len(args) >= 2:
        merge(args[1], args[2:], intro=world.FORMAT + "\n")
    elif args[:1] == ["--split"] and len(args) >= 3:
        split(args[1], args[2], args[3:])
    elif args[:1] == ["--over"] and len(args) >= 4:
        over(args[1], args[2], args[3:])
    elif args[:1] == ["--of"] and len(args) >= 3:
        of(args[1], args[2:])
    elif args[:1] == ["--own"] and len(args) == 3:
        own(args[1], args[2])
    elif args[:1] == ["--every"] and len(args) == 2:
        print("".join(p["name"] + "\n" for p in plan.read(args[1])["packages"]), end="")
    elif args[:1] == ["--from-cross"] and len(args) == 2:
        print("".join(f + "\n" for f in plan.from_cross(plan.read(args[1]))), end="")
    elif args and not args[0].startswith("--"):
        merge(args[0], args[1:])
    else:
        fatal(usage)


if __name__ == "__main__":
    main(sys.argv[1:])
