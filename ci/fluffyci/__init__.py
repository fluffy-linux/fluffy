"""CI's shared code: the binary cache's registry, and world manifests."""
import os
import sys

# The checkout: ci/'s parent.
REPO = os.path.dirname(os.path.dirname(os.path.dirname(os.path.realpath(__file__))))
BUILDKITE = os.environ.get("BUILDKITE") == "true"


def log(*a):
    print(*a, file=sys.stderr, flush=True)


def section(name):
    """On Buildkite, a collapsed section of the log; swbuild, run after it,
    stays in it until it starts one of its own (FLUFFY_BK_SECTION)."""
    if BUILDKITE and os.environ.get("FLUFFY_BK_SECTION") != name:
        log(f"--- {name}")
        os.environ["FLUFFY_BK_SECTION"] = name


def fatal(msg):
    """msg, and exit 1; on Buildkite the failing section opens."""
    if BUILDKITE:
        log("^^^ +++")
    log(msg)
    sys.exit(1)
