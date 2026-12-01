"""World manifests: the signed fstab of a promoted plan (see ci/promote).
Trusted keys are /etc/sw/<source>.fstab.pub, or on a system with none (a
CI agent) the checkout's etc/sw/*.fstab.pub."""
import glob
import os
import re
import shutil
import subprocess

from . import REPO


def commit_tag(commit, mode):
    """A commit's world's tag: world.<commit>, with .cross for a cross
    world."""
    return "world." + commit + (".cross" if mode == "cross" else "")


def branch_tag(branch, mode):
    """The branch's moving tag: world.branch-<hex of its UTF-8 bytes>, with
    .cross for a cross world (OCI tags can't hold every branch name)."""
    return commit_tag("branch-" + branch.encode().hex(), mode)


def signify():
    for c in ("signify-openbsd", "signify"):
        if shutil.which(c):
            return c
    raise SystemExit("world: no signify (Debian and Ubuntu: apt-get install signify-openbsd)")


def keys():
    k = sorted(glob.glob("/etc/sw/*.fstab.pub")) or sorted(glob.glob(os.path.join(REPO, "etc/sw/*.fstab.pub")))
    if not k:
        raise SystemExit("world: no trusted keys (/etc/sw/*.fstab.pub)")
    return k


def verify(fstab, sig):
    """The header of the world manifest fstab ({"commit", "created",
    "mode", "branch", "targets"}), if sig is a good signature of it by a
    trusted key and it is a world manifest of format 1; else None."""
    s = signify()
    if not any(subprocess.run([s, "-V", "-q", "-p", k, "-m", fstab, "-x", sig],
                              stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL).returncode == 0 for k in keys()):
        return None
    with open(fstab, encoding="utf-8") as f:
        lines = f.read().split("\n")
    if lines[0] != "# fluffy-world 1":
        return None
    head = {}
    for line in lines[1:]:
        if not line.startswith("#"):
            break
        m = re.fullmatch(r"# (commit|created|mode|branch|targets) (.*)", line)
        if m:
            head[m.group(1)] = m.group(2)
    if not (re.fullmatch(r"[0-9a-f]{40}", head.get("commit", "")) and head.get("mode") in ("cross", "native")
            and re.fullmatch(r"\d{4}-\d\d-\d\dT\d\d:\d\d:\d\dZ", head.get("created", ""))
            and head.get("branch")):
        return None
    return head
