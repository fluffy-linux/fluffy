"""fstab(5) files, read through libmount (libmount.so.1, by ctypes), as
swbuild reads them.  swbuild alone writes their lines: a build root's
fstab, the rows CI's steps pass on, a world manifest's rows.  ci/ reads
them and never makes one.  A line libmount can't parse is fatal, not
skipped as libmount would skip it."""
import ctypes
import re

from . import fatal

_P = ctypes.c_void_p
_ERRCB = ctypes.CFUNCTYPE(ctypes.c_int, _P, ctypes.c_char_p, ctypes.c_int)
_lib = ctypes.CDLL("libmount.so.1")
for _name, _res, _args in (
        ("mnt_new_table", _P, []),
        ("mnt_table_set_parser_errcb", ctypes.c_int, [_P, _ERRCB]),
        ("mnt_table_parse_file", ctypes.c_int, [_P, ctypes.c_char_p]),
        ("mnt_new_iter", _P, [ctypes.c_int]),
        ("mnt_table_next_fs", ctypes.c_int, [_P, _P, ctypes.POINTER(_P)]),
        ("mnt_fs_get_source", ctypes.c_char_p, [_P]),
        ("mnt_fs_get_target", ctypes.c_char_p, [_P]),
        ("mnt_fs_get_option", ctypes.c_int,
         [_P, ctypes.c_char_p, ctypes.POINTER(ctypes.POINTER(ctypes.c_char)), ctypes.POINTER(ctypes.c_size_t)]),
        ("mnt_free_iter", None, [_P]),
        ("mnt_unref_table", None, [_P])):
    _f = getattr(_lib, _name)
    _f.restype, _f.argtypes = _res, _args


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


def lines(path):
    """The lines of the fstab path, in order, each {"line" (as the file
    has it), "source", "target", "recipe", "image", "needs"}: recipe and
    image its X-fluffy.recipe-checksum and .image-checksum (None without
    one), needs its X-fluffy.needs, a list."""
    with open(path, encoding="utf-8") as f:
        text = [l for l in f.read().split("\n") if l.strip() and not l.lstrip().startswith("#")]
    bad = []
    errcb = _ERRCB(lambda tb, filename, line: bad.append(line) or -1)
    tb = _lib.mnt_new_table()
    if not tb:
        fatal("fstab: libmount: no table")
    it = None
    try:
        _lib.mnt_table_set_parser_errcb(tb, errcb)
        rc = _lib.mnt_table_parse_file(tb, path.encode())
        if rc or bad:
            fatal(f"fstab: {path}: libmount could not parse it" + (f" (line {bad[0]})" if bad else f" ({rc})"))
        it, fs, out = _lib.mnt_new_iter(0), _P(), []
        while _lib.mnt_table_next_fs(tb, it, ctypes.byref(fs)) == 0:
            needs = _option(fs, "X-fluffy.needs")
            out.append({"source": _lib.mnt_fs_get_source(fs).decode(),
                        "target": _lib.mnt_fs_get_target(fs).decode(),
                        "recipe": _checksum(path, fs, "X-fluffy.recipe-checksum"),
                        "image": _checksum(path, fs, "X-fluffy.image-checksum"),
                        "needs": needs.split(",") if needs else []})
    finally:
        if it:
            _lib.mnt_free_iter(it)
        _lib.mnt_unref_table(tb)
    if len(out) != len(text):
        fatal(f"fstab: {path}: {len(text)} lines, but libmount read {len(out)}")
    for line, entry in zip(text, out):
        entry["line"] = line
    return out
