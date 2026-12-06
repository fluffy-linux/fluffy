#!/usr/bin/env python3
"""ci/needs.py ROWS: the packages the lines of the fstab ROWS need
(X-fluffy.needs) that have no line there, a name a line: what a boot
test's rows still lack to deploy its targets and all they need, by the
lines themselves (ci/step's needs_rows fetches their rows and asks
again, until none is missing).  A -passN build is no package a system
installs: a NEED of one is read as its final, which must have a line of
its own (as swbuild deploy and swctl read them); a -passN's line counts
for nothing."""
import os
import re
import sys

sys.dont_write_bytecode = True
sys.path.insert(0, os.path.dirname(os.path.realpath(__file__)))
from fluffyci import fatal, fstab  # noqa: E402

PASS = re.compile(r"-pass[0-9]+$")


def main(args):
    if len(args) != 1:
        fatal(f"Usage: {sys.argv[0]} ROWS")
    finals, needed = set(), set()
    for line in fstab.lines(args[0]):
        if re.search(r"-pass[0-9]+-[^/]*\.squashfs$", line["source"]):
            continue
        if not line["target"].startswith("/sw/"):
            fatal(f"ci/needs.py: a line mounts no /sw/NAME: {line['target']}")
        finals.add(line["target"][len("/sw/"):])
        needed.update(PASS.sub("", n) for n in line["needs"])
    for name in sorted(needed - finals):
        print(name)


if __name__ == "__main__":
    main(sys.argv[1:])
