"""CI's shared code: the log (log, section, fatal) and the checkout
(REPO) here; the binary cache's registry (registry), world manifests
(world), fstab lines read through libmount (fstab), swbuild plan's
records (plan), and the kernel and SDK a browser pins beside Unkernel's
seed (pinned)."""
import os
import sys

# The checkout: ci/'s parent.
REPO = os.path.dirname(os.path.dirname(os.path.dirname(os.path.realpath(__file__))))
# On Buildkite: BUILDKITE set, as the shell tests it (test -v BUILDKITE).
BUILDKITE = "BUILDKITE" in os.environ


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
