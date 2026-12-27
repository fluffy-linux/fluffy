#!/usr/bin/env python3
"""ci/compare.py OURS THEIRS [PKG...]: the packages of a world that no
machine runs (unkernel-world, WebAssembly's) beside the same ones of the
machine's world that built them, file by file.  OURS and THEIRS are the
two worlds' lines (a build's rows, a world's manifest); PKG..., these
packages alone.  As root (the images are mounted: fluffyci.registry).

A package can build without an error and be wrong all the same: a test of
its configure's that can't run while it is built is answered by a guess, a
source leaves functions out for a machine that it doesn't know, a path of
the build stays in a file.  Both worlds are built from the same recipes,
so what differs between them has a reason.  ci/compare.tsv has each: a
line with the package, a sign, a pattern (fnmatch's, whose * takes a / too)
and the reason, tabs between them; # begins a comment.  The signs:

  +  only our package has the file
  -  only theirs has it
  ~  both have it, and they differ, in what it holds (a link: in where it
     points) or in its mode
  !  our file names a directory of the build, theirs doesn't
  <  theirs, a library, gives a function or a variable that ours doesn't:
     the pattern is of PATH:NAME
  n  theirs needs a library that ours doesn't: PATH:NAME

Programs, libraries and Python's compiled files differ by nature, and
count by their names, by the paths in them, and by what they give and
need.  A difference that isn't in the list fails, and so does a line of
the list that is true no more.

Environment: FLUFFY_CACHE_REGISTRY, the registry that the images are
fetched from, by the sha256 in their lines."""
import concurrent.futures
import fnmatch
import os
import re
import struct
import sys
import tempfile
from itertools import repeat

# (-I leaves the script's directory off sys.path.)
sys.path.insert(0, os.path.dirname(os.path.realpath(__file__)))
from fluffyci import REPO, fatal, fstab, log, registry, world  # noqa: E402

EXPECTED = os.path.join(REPO, "ci/compare.tsv")
# What is there only while a package is built: the packages it builds with,
# where it is installed to, and its compiler.
BUILD = re.compile(rb"/sysroot/|/sw/\.build/|/sw/wasm-toolchain/")
PLATFORM = re.compile("|".join(world.PLATFORMS))
ELF, WASM, AR = b"\x7fELF", b"\0asm", b"!<arch>\n"


def tree(top):
    """The files and links below the directory top: their paths in it, by
    the same path with whichever platform it names left out
    (_sysconfigdata__linux_x86_64-linux-gnu.py)."""
    found = {}
    for d, dirs, names in os.walk(top):
        for n in names + [n for n in dirs if os.path.islink(os.path.join(d, n))]:
            path = os.path.relpath(os.path.join(d, n), top)
            found[PLATFORM.sub("PLATFORM", path)] = path
    return found


def content(path):
    """The file's bytes; a link's, where it points."""
    if os.path.islink(path):
        return os.fsencode(PLATFORM.sub("PLATFORM", os.readlink(path)))
    with open(path, "rb") as f:
        return f.read()


def compiled(path, data):
    return data.startswith((ELF, WASM, AR)) or path.endswith(".pyc")


def number(data, at):
    """The LEB128 number at data[at:], and where it ends."""
    value = shift = 0
    while True:
        byte = data[at]
        at += 1
        value |= (byte & 0x7F) << shift
        shift += 7
        if byte < 0x80:
            return value, at


def elf(data):
    """The ELF file that data is, or that it carries as a linked
    WebAssembly file (sw/wasm64-ld: its section linux.elf); or None."""
    if data.startswith(ELF):
        return data
    at = 8
    while data.startswith(WASM) and at < len(data):
        kind = data[at]
        size, at = number(data, at + 1)
        length, name = number(data, at)
        if kind == 0 and data[name:name + length] == b"linux.elf":
            return data[name + length:at + size]
        at += size
    return None


def linked(data):
    """What the program or library data gives to others, {name: whether it
    is weak} of the symbols that its dynamic symbol table defines, the
    versions' own left out; and the names of the libraries it needs."""
    data, gives, needs = elf(data), {}, set()
    if data is None:
        return gives, needs
    table, = struct.unpack_from("<Q", data, 40)
    size, count = struct.unpack_from("<HH", data, 58)
    sections = [struct.unpack_from("<IIQQQQIIQQ", data, table + i * size) for i in range(count)]
    for _, kind, _, _, start, length, link, *_ in sections:
        def text(at):
            at += sections[link][4]
            return data[at:data.index(b"\0", at)].decode()
        if kind == 11:  # SHT_DYNSYM
            for at in range(start + 24, start + length, 24):
                name, info, _, section = struct.unpack_from("<IBBH", data, at)
                if section not in (0, 0xFFF1):  # SHN_UNDEF, SHN_ABS
                    gives[text(name)] = info >> 4 == 2  # STB_WEAK
        if kind == 6:  # SHT_DYNAMIC
            for at in range(start, start + length, 16):
                tag, value = struct.unpack_from("<QQ", data, at)
                if tag == 1:  # DT_NEEDED
                    needs.add(text(value))
    return gives, needs


def interface(name):
    """The name as both compilers and both C++ libraries give it, or None:
    of the names in C++, those that speak of the standard library differ
    (std's, and its strings': cxx11), and a constructor or destructor has
    two forms, of which clang makes the second alone where nothing can use
    the first."""
    if name.startswith("_Z"):
        if re.search(r"St|S[absiod]|cxx11", name):
            return None
        name = re.sub(r"([CD])1(?=E)", r"\g<1>2", name)
    return name


def library(name):
    """The needed library as it is called here, or None: the C library's
    and the compiler's own count for nothing (what they have, a compiler
    may do without a call)."""
    if re.match(r"(ld-linux-.*|libc|libm|libgcc_s)\.so\.", name):
        return None
    return "libc++.so.1" if name == "libstdc++.so.6" else name


def differences(ours, theirs):
    """The differences between a package's two directories, as (sign,
    path)."""
    a, b = tree(ours), tree(theirs)
    for key in sorted(a.keys() | b.keys()):
        if key not in a:
            yield "-", b[key]
            continue
        one = os.path.join(ours, a[key])
        x, y = content(one), b""
        if key not in b:
            yield "+", a[key]
        else:
            other = os.path.join(theirs, b[key])
            y = content(other)
            both = compiled(a[key], x) and compiled(b[key], y)
            if os.lstat(one).st_mode != os.lstat(other).st_mode or not both and x != y:
                yield "~", a[key]
            if both:
                (gives, needs), (theirs_gives, theirs_needs) = linked(x), linked(y)
                for n in sorted({library(n) for n in theirs_needs} - needs - {None}):
                    yield "n", f"{a[key]}:{n}"
                if ".so" in os.path.basename(a[key]):
                    strong = {interface(n) for n, weak in theirs_gives.items() if not weak}
                    for n in sorted(strong - {interface(n) for n in gives} - {None}):
                        yield "<", f"{a[key]}:{n}"
        if BUILD.search(x) and not BUILD.search(y):
            yield "!", a[key]


def expected(path):
    """The lines of the list path: {package: [(sign, pattern), ...]}."""
    out = {}
    with open(path) as f:
        for i, line in enumerate(f, 1):
            if not line.strip() or line.startswith("#"):
                continue
            fields = line.rstrip("\n").split("\t")
            if len(fields) != 4 or fields[1] not in ("+", "-", "~", "!", "<", "n") or not all(fields):
                fatal(f"compare: {path}: line {i} is not PACKAGE, SIGN, PATTERN and REASON between tabs")
            out.setdefault(fields[0], []).append((fields[1], fields[2]))
    return out


def compare(ours, theirs, name, tmp):
    """The differences between the packages of the lines ours and theirs,
    their images fetched from the registry name and mounted in tmp."""
    reg, at = registry.Registry(name, None, what="compare"), os.path.join(tmp, ours["package"])
    with reg.mounted(ours, at + ".ours") as a, reg.mounted(theirs, at + ".theirs") as b:
        return list(differences(a, b))


def main(args):
    name = os.environ.get("FLUFFY_CACHE_REGISTRY")
    if len(args) < 2 or not name:
        fatal(f"Usage: FLUFFY_CACHE_REGISTRY=REGISTRY {sys.argv[0]} OURS THEIRS [PKG...]")
    ours, theirs = fstab.by_package(args[0]), fstab.by_package(args[1])
    # (One image of both: a language pack.)
    both = [p for p in ours if p in theirs and ours[p]["image"] != theirs[p]["image"]]
    for p in args[2:]:
        if p not in both:
            fatal(f"compare: {p} is not in both worlds, or one image")
    right, wrong = expected(EXPECTED), []
    if not args[2:]:
        wrong += [f"{p}: in the list, and not in both worlds" for p in right if p not in both]
    pkgs = args[2:] or both
    # (Processes, no threads: a command started by one thread has for a
    # moment what the others have open, and an image is busy then.)
    with tempfile.TemporaryDirectory() as tmp, concurrent.futures.ProcessPoolExecutor(8) as pool:
        jobs = pool.map(compare, [ours[p] for p in pkgs], [theirs[p] for p in pkgs], repeat(name), repeat(tmp))
        for p, found in zip(pkgs, jobs):
            left = set(right.get(p, []))
            for sign, path in found:
                known = {(s, g) for s, g in right.get(p, []) if s == sign and fnmatch.fnmatchcase(path, g)}
                left -= known
                if not known:
                    wrong.append(f"{p}\t{sign}\t{path}")
            wrong += [f"{p}\t{sign}\t{pattern}\tin the list, and not so" for sign, pattern in sorted(left)]
    log(f"compare: {len(pkgs)} packages")
    if wrong:
        fatal("\n".join(wrong) + f"\ncompare: {len(wrong)} differences that ci/compare.tsv doesn't have, or has and are none")


if __name__ == "__main__":
    main(sys.argv[1:])
