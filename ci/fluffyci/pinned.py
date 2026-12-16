"""The kernel and the SDK a browser pins beside Unkernel's seed (NOTES,
"Unkernel in the browser: the pin"; the user, 2026-12-15: a visitor is
locked to exactly what booted on the first visit, the seed, the kernel and
the SDK): unkernel's vmlinux32.wasm, and unkernel-sdk's tree, the modules
the page imports, both of the seed's own world, each named by its content
as the seed and its template are: the kernel vmlinux32-<sha256>.wasm, the
SDK the directory sdk-<sha256 of its tree>/ (tree).  ci/unkernel-seed puts
them beside the seed (stage) and names them in seed.json;
ci/unkernel-boot.mjs boots them; ci/unkernel-publish checks each against
its name and uploads them in the seed's commit, at whose revision the
page reads them for good."""
import hashlib
import os
import shutil

from . import fatal, fstab, registry

# Each: its package, and its path in the package (/sw/<package>/<path>).
KERNEL = ("unkernel", "share/unkernel/vmlinux32.wasm")
SDK = ("unkernel-sdk", "share/unkernel-sdk")


def sha256(path):
    with open(path, "rb") as f:
        return hashlib.file_digest(f, "sha256").hexdigest()


def tree(top):
    """(the sha256 of the directory top's tree, its file count).  The
    tree's: of the lines sha256sum prints for its files, named by their
    paths from top, in byte order, as

        cd top && find . -type f -printf '%P\\0' | LC_ALL=C sort -z |
            xargs -0 sha256sum | sha256sum

    gives it.  Fatal on anything but files and directories: a dataset's
    tree holds files alone, and Pages none of a link."""
    files = []
    for d, dirs, names in os.walk(top):
        for n in dirs + names:
            p = os.path.join(d, n)
            if os.path.islink(p) or not (os.path.isdir(p) or os.path.isfile(p)):
                fatal(f"pinned: {p}: neither a file nor a directory")
        files += [os.path.relpath(os.path.join(d, n), top) for n in names]
    files.sort(key=os.fsencode)
    listing = "".join(f"{sha256(os.path.join(top, f))}  {f}\n" for f in files)
    return hashlib.sha256(listing.encode()).hexdigest(), len(files)


def stage(lines_path, name, out, tmp):
    """The kernel and the SDK of the packages the fstab lines_path names
    (a signed world's manifest, or a build's rows), their images fetched
    by their sha256 from the registry name, anonymously, and unpacked in
    tmp, put in out by their names; their entries in seed.json:
    {"kernel": {"file", "size", "sha256"}, "sdk": {"dir", "files",
    "sha256"}}."""
    lines = fstab.by_package(lines_path)
    reg = registry.Registry(name, None, what="pinned")
    root = {}
    for pkg, _ in (KERNEL, SDK):
        if pkg not in lines:
            fatal(f"pinned: {lines_path} has no {pkg}")
        root[pkg] = os.path.join(tmp, pkg)
        reg.unpack(lines[pkg], root[pkg])
    kernel = os.path.join(root[KERNEL[0]], KERNEL[1])
    k = sha256(kernel)
    kfile = f"vmlinux32-{k}.wasm"
    shutil.copyfile(kernel, os.path.join(out, kfile))
    sdk = os.path.join(root[SDK[0]], SDK[1])
    t, n = tree(sdk)
    sdir = f"sdk-{t}"
    # (One there already, of a run before into out, is kept if it is
    # that tree: a name is its content.)
    dst = os.path.join(out, sdir)
    if not os.path.exists(dst):
        shutil.copytree(sdk, dst)
    elif tree(dst) != (t, n):
        fatal(f"pinned: {dst} is there, and not that tree (a run cut short: look, then remove it)")
    return {
        "kernel": {"file": kfile, "size": os.path.getsize(kernel), "sha256": k},
        "sdk": {"dir": sdir + "/", "files": n, "sha256": t},
    }
