"""The kernels and the SDK a browser pins beside Unkernel's seed (NOTES,
"Unkernel in the browser: the pin"; the user, 2026-12-15: a visitor is
locked to exactly what booted on the first visit, the seed, the kernel and
the SDK): unkernel's vmlinux32.wasm, for one processor, its
vmlinux32-smp.wasm, for several, and unkernel-sdk's tree, the modules
the page imports, all of the seed's own world, by the names they are
published by: the kernels by their own and .gz, the SDK the directory
sdk/, its tree's sha256 (tree) in seed.json.  (Hugging Face sends a file
of this size as it is, and a kernel is a third as large gzipped; the SDK
unpacks it, js/core/load.ts.  gzip, as every browser's DecompressionStream
has it, and not zstd.)  ci/unkernel-seed puts them beside the
seed (stage) and names them in seed.json; ci/unkernel-boot.mjs boots
them; ci/unkernel-publish checks each against seed.json and uploads them
in the seed's directory, where the page reads them for good.

And what the page carries itself, which isn't pinned: the console's
terminal (libghostty-vt's wasm, ghostty-vt's) and the Wayland apps'
compositor (wland's modules and wasm), files of the page's source on the
fluffy repository's branch pages, which must be the world's byte for byte
(the user, 2026-12-18: "The page's copy must equal CI's output byte for
byte"): page checks them."""
import gzip
import hashlib
import os
import shutil
import subprocess

from . import fatal, fstab, registry

# Each: its package, and its path in the package (/sw/<package>/<path>).
KERNEL = ("unkernel", "share/unkernel/vmlinux32.wasm")
KERNEL_SMP = ("unkernel", "share/unkernel/vmlinux32-smp.wasm")
SDK = ("unkernel-sdk", "share/unkernel-sdk")
# What the page carries, each with its path in the page's source too: a
# file or a directory; and where that source is, the branch pages (which
# Pages deploys: read from git, not the site, whose caches lag a push).
CONSOLE = ("ghostty-vt", "share/ghostty-vt/ghostty-vt.wasm", "ghostty-vt.wasm")
WINDOWS = ("wland", "share/wland", "wland")
PAGES = ("https://github.com/fluffy-linux/fluffy.git", "refs/heads/pages")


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
    """The kernels and the SDK of the packages the fstab lines_path names
    (a signed world's manifest, or a build's rows), their images fetched
    by their sha256 from the registry name, anonymously, and unpacked in
    tmp, put in out by their names; their entries in seed.json:
    {"kernel": {"file", "size", "sha256"}, "kernel-smp": the same,
    "sdk": {"dir", "files", "sha256"}}."""
    lines = fstab.by_package(lines_path)
    reg = registry.Registry(name, None, what="pinned")
    root = {}
    for pkg, _ in (KERNEL, SDK):
        if pkg not in lines:
            fatal(f"pinned: {lines_path} has no {pkg}")
        root[pkg] = os.path.join(tmp, pkg)
        reg.unpack(lines[pkg], root[pkg])
    entries = {}
    for key, (pkg, path) in (("kernel", KERNEL), ("kernel-smp", KERNEL_SMP)):
        kfile = os.path.basename(path) + ".gz"
        kernel = os.path.join(out, kfile)
        # (No time in it: the same kernel is the same file, which a browser
        # that has it doesn't fetch again.)
        with open(os.path.join(root[pkg], path), "rb") as plain, open(kernel, "wb") as packed:
            packed.write(gzip.compress(plain.read(), 9, mtime=0))
        entries[key] = {"file": kfile, "size": os.path.getsize(kernel), "sha256": sha256(kernel)}
    sdk = os.path.join(root[SDK[0]], SDK[1])
    t, n = tree(sdk)
    sdir = "sdk"
    # (One there already is a run's before into out: a seed's files are
    # of one run.)
    dst = os.path.join(out, sdir)
    if os.path.exists(dst):
        fatal(f"pinned: {dst} is there already (a run before into {out}: look, then remove it)")
    shutil.copytree(sdk, dst)
    return entries | {"sdk": {"dir": sdir + "/", "files": n, "sha256": t}}


def page(lines_path, name, tmp):
    """Fatal unless the page's copies (PAGES: the branch's newest commit,
    fetched by git into a repository of tmp's own, so that nothing of the
    checkout's is touched, as root too) are those of the packages the
    fstab lines_path names, their images fetched by their sha256 from the
    registry name and unpacked in tmp: ghostty-vt's, and in Unkernel's
    whole world wland's (the light world has no Wayland; its page is the
    same source)."""
    lines = fstab.by_package(lines_path)
    parts = [CONSOLE] + ([WINDOWS] if "unkernel-world" in lines else [])
    url, ref = PAGES
    git, copy = os.path.join(tmp, "pages.git"), os.path.join(tmp, "pages")
    os.mkdir(copy)
    for cmd in (["init", "--quiet", "--bare", git],
                ["-C", git, "fetch", "--quiet", "--depth=1", url, ref],
                ["-C", git, f"--work-tree={copy}", "checkout", "FETCH_HEAD", "--", *(own for _, _, own in parts)]):
        if subprocess.run(["git", *cmd]).returncode != 0:
            fatal(f"page: git {' '.join(cmd)} failed")
    reg = registry.Registry(name, None, what="page")
    digest = lambda p: tree(p)[0] if os.path.isdir(p) else sha256(p)
    for pkg, path, own in parts:
        if pkg not in lines:
            fatal(f"page: {lines_path} has no {pkg}")
        root = os.path.join(tmp, pkg)
        reg.unpack(lines[pkg], root)
        built, had = digest(os.path.join(root, path)), digest(os.path.join(copy, own))
        if had != built:
            fatal(f"page: {url} {ref}'s {own} is sha256 {had}, {pkg}'s {path} {built}: the page's copy is to be the world's")
