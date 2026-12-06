#!/usr/bin/env python3
"""rows.py OUT FSTAB...: the lines of the FSTABs (CI's rows: the build
steps' fstab:<pkg> meta-data, a root's fstab, a world manifest), each
once, sorted by its image's file, as the fstab OUT, replaced whole, with
no comment: so that a step's rows are the same whatever order they came
in.  Through libmount (fluffyci.fstab), as every fstab ci/ reads and
writes.  Two different lines of one image are fatal."""
import os
import sys

# (-I leaves the script's directory off sys.path.)
sys.path.insert(0, os.path.dirname(os.path.realpath(__file__)))
from fluffyci import fatal, fstab  # noqa: E402


def main(args):
    if not args:
        fatal(f"Usage: {sys.argv[0]} OUT FSTAB...")
    by_file = {}
    for path in args[1:]:
        for row in fstab.lines(path):
            if by_file.setdefault(row["source"], row) != row:
                fatal(f"rows: two lines of {row['source']} ({path})")
    fstab.write(args[0], [by_file[s] for s in sorted(by_file)])


if __name__ == "__main__":
    main(sys.argv[1:])
