"""CI's shared code: the binary cache's registry, and world manifests."""
import os
import sys

BUILDKITE = os.environ.get("BUILDKITE") == "true"


def log(*a):
    print(*a, file=sys.stderr, flush=True)


def section(name):
    """On Buildkite, a collapsed section of the log."""
    if BUILDKITE:
        log(f"--- {name}")


def fatal(msg):
    """msg, and exit 1; on Buildkite the failing section opens."""
    if BUILDKITE:
        log("^^^ +++")
    log(msg)
    sys.exit(1)
