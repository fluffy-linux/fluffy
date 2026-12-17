"""fstab(5) files, read and written through libmount (libmount.so.1, by
ctypes), as swbuild reads and writes them: every fstab ci/ reads (a build
root's, the rows CI's steps pass on, a world manifest) or writes (a world
manifest: promote copies the rows' lines under its header) goes through
here, never as text.  swbuild alone makes lines; ci/ only copies them.  A
line libmount can't parse is fatal, not skipped as libmount would skip
it."""
import ctypes
import re

from . import fatal

_P = ctypes.c_void_p
_S = ctypes.c_char_p
_I = ctypes.c_int
_ERRCB = ctypes.CFUNCTYPE(_I, _P, _S, _I)
_lib = ctypes.CDLL("libmount.so.1")
for _name, _res, _args in (
        ("mnt_new_table", _P, []),
        ("mnt_table_enable_comments", None, [_P, _I]),
        ("mnt_table_set_parser_errcb", _I, [_P, _ERRCB]),
        ("mnt_table_parse_fstab", _I, [_P, _S]),
        ("mnt_table_get_intro_comment", _S, [_P]),
        ("mnt_table_set_intro_comment", _I, [_P, _S]),
        ("mnt_table_add_fs", _I, [_P, _P]),
        ("mnt_table_replace_file", _I, [_P, _S]),
        ("mnt_new_iter", _P, [_I]),
        ("mnt_table_next_fs", _I, [_P, _P, ctypes.POINTER(_P)]),
        ("mnt_new_fs", _P, []),
        ("mnt_fs_get_source", _S, [_P]),
        ("mnt_fs_get_target", _S, [_P]),
        ("mnt_fs_get_fstype", _S, [_P]),
        ("mnt_fs_get_options", _S, [_P]),
        ("mnt_fs_get_freq", _I, [_P]),
        ("mnt_fs_get_passno", _I, [_P]),
        ("mnt_fs_set_source", _I, [_P, _S]),
        ("mnt_fs_set_target", _I, [_P, _S]),
        ("mnt_fs_set_fstype", _I, [_P, _S]),
        ("mnt_fs_set_options", _I, [_P, _S]),
        ("mnt_fs_set_freq", _I, [_P, _I]),
        ("mnt_fs_set_passno", _I, [_P, _I]),
        ("mnt_fs_get_option", _I,
         [_P, _S, ctypes.POINTER(ctypes.POINTER(ctypes.c_char)), ctypes.POINTER(ctypes.c_size_t)]),
        ("mnt_free_iter", None, [_P]),
        ("mnt_unref_fs", None, [_P]),
        ("mnt_unref_table", None, [_P])):
    _f = getattr(_lib, _name)
    _f.restype, _f.argtypes = _res, _args

# A line's fields, as libmount gets and sets them.
_STR = ("source", "target", "fstype", "options")
_INT = ("freq", "passno")


def _text(b):
    return None if b is None else b.decode()


def _bytes(s):
    return None if s is None else s.encode()


def _ok(rc, what):
    """rc, libmount's return (-errno on failure), fatal if negative."""
    if rc < 0:
        fatal(f"fstab: {what}: libmount failed ({rc})")
    return rc


def _table():
    tb = _lib.mnt_new_table()
    if not tb:
        fatal("fstab: libmount: no table")
    # The comments kept: a world manifest's header is its intro comment.
    _lib.mnt_table_enable_comments(tb, 1)
    return tb


def _option(fs, key):
    """The value of fs's option key, unquoted; None without one."""
    v, n = ctypes.POINTER(ctypes.c_char)(), ctypes.c_size_t()
    rc = _lib.mnt_fs_get_option(fs, key.encode(), ctypes.byref(v), ctypes.byref(n))
    if rc == 1:
        return None
    if rc:
        fatal(f"fstab: libmount could not read the option {key} ({rc})")
    s = ctypes.string_at(v, n.value).decode() if v else ""
    return s[1:-1] if len(s) > 1 and s[0] == s[-1] == '"' else s


def _checksum(path, fs, key):
    s = _option(fs, key)
    if s is not None and not re.fullmatch(r"[0-9a-f]{64}", s):
        fatal(f"fstab: {path}: a line's {key} is no sha256: {s}")
    return s


# An image's file name, PKG-VERSION.SHA256.squashfs, as swbuild names it
# (common.sh's image_path): its package and sha256 are in it.
IMAGE = re.compile(r"(.+)-([^-]+)\.([0-9a-f]{64})\.squashfs")


def image_parts(source):
    """source's (package, version, sha256), or None if it is no image so
    named, as common.sh's image_parts reads it."""
    m = IMAGE.fullmatch(source.rsplit("/", 1)[-1])
    return m.groups() if m else None


def read(path):
    """The fstab path: (its intro comment, the comment lines before its
    first line up to a blank one, as the file has them, "" without one;
    its lines, in order, each {"source", "target", "fstype", "options",
    "freq", "passno", "recipe", "size", "package", "image", "needs"}:
    recipe its X-fluffy.recipe-checksum, size its X-fluffy.size (an int),
    package and image the package and sha256 its image's name carries
    (image_parts), each None without one; needs the packages its
    X-fluffy.needs names, a list)."""
    bad = []
    errcb = _ERRCB(lambda tb, filename, line: bad.append(line) or -1)
    tb = _table()
    it = None
    try:
        _lib.mnt_table_set_parser_errcb(tb, errcb)
        rc = _lib.mnt_table_parse_fstab(tb, path.encode())
        if rc or bad:
            fatal(f"fstab: {path}: libmount could not parse it" + (f" (line {bad[0]})" if bad else f" ({rc})"))
        intro = _text(_lib.mnt_table_get_intro_comment(tb)) or ""
        it, fs, out = _lib.mnt_new_iter(0), _P(), []
        while _lib.mnt_table_next_fs(tb, it, ctypes.byref(fs)) == 0:
            line = {k: _text(getattr(_lib, "mnt_fs_get_" + k)(fs)) for k in _STR}
            line.update({k: getattr(_lib, "mnt_fs_get_" + k)(fs) for k in _INT})
            parts = image_parts(line["source"] or "")
            needs, size = _option(fs, "X-fluffy.needs"), _option(fs, "X-fluffy.size")
            if size is not None and not re.fullmatch(r"[0-9]+", size):
                fatal(f"fstab: {path}: a line's X-fluffy.size is no byte count: {size}")
            out.append({**line, "recipe": _checksum(path, fs, "X-fluffy.recipe-checksum"),
                        "size": None if size is None else int(size),
                        "package": parts[0] if parts else None, "image": parts[2] if parts else None,
                        "needs": needs.split(",") if needs else []})
    finally:
        if it:
            _lib.mnt_free_iter(it)
        _lib.mnt_unref_table(tb)
    return intro, out


def lines(path):
    """The lines of the fstab path (read)."""
    return read(path)[1]


def write(path, rows, intro=""):
    """The fstab path, replaced, made of rows (lines as read gives them; other
    keys are ignored), after intro, its intro comment ("#" lines, each
    ending in a newline)."""
    tb = _table()
    try:
        if intro:
            _ok(_lib.mnt_table_set_intro_comment(tb, intro.encode()), path)
        for line in rows:
            fs = _lib.mnt_new_fs()
            if not fs:
                fatal("fstab: libmount: no line")
            try:
                for k in _STR:
                    _ok(getattr(_lib, "mnt_fs_set_" + k)(fs, _bytes(line[k])), path)
                for k in _INT:
                    _ok(getattr(_lib, "mnt_fs_set_" + k)(fs, line[k]), path)
                _ok(_lib.mnt_table_add_fs(tb, fs), path)
            finally:
                # The table holds its own reference.
                _lib.mnt_unref_fs(fs)
        _ok(_lib.mnt_table_replace_file(tb, path.encode()), path)
    finally:
        _lib.mnt_unref_table(tb)


def by_package(path):
    """The lines of the fstab path that name a package's image and carry
    its recipe checksum, by package.  A second line of a package's image
    is fatal, as in swbuild's table_names, so that ci/ and swbuild never
    take different lines of one package."""
    out, seen = {}, {}
    for l in lines(path):
        if not l["package"]:
            continue
        if l["package"] in seen:
            fatal(f"fstab: {path}: two lines of {l['package']}: {seen[l['package']]} and {l['source']}")
        seen[l["package"]] = l["source"]
        if l["recipe"] and l["image"]:
            out[l["package"]] = l
    return out
