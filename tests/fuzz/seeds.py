"""Deterministic parser contracts. Binary samples omit the final checksum."""
from hashlib import blake2b
import os
import struct

ZERO = bytes(32)
WINDOWS = os.name == "nt"


def u32(n):
    return struct.pack("<I", n)


def u64(n):
    return struct.pack("<Q", n)


def path(s):
    return u32(len(s)) + s


def digest(body):
    return blake2b(body, digest_size=32).digest()


def gnu():
    good = [b"sf: main.c", b"sf: main.c dir/a\\ b.h a\\#b.h $$x\n",
            b"sf:\tmain.c \\\r\n a.h\r\n", b"sf: dir\\\\file a.h a.h\n",
            b"sf: " + b"x" * 65536]
    bad = [b"sf:", b"x: main.c", b"sf: main.c\nsf: other.c\n", b"sf: a\x00b",
           b"sf: a\\", b"sf: x\r", b"sf: a#b", b"sf: a$b", b"sf: " + b"x" * 65537]
    return good, bad


def msvc():
    def doc(include):
        return b'{"Version":"1.2","Data":{"Source":"main.c","Includes":["' + include + b'"]}}'

    good = [doc(b"a.h"), doc(b"workspace/dir/a.h"), doc(b"dir\\\\name.h"),
            doc(b"\\u00e9\\ud83d\\ude00.h"), doc("é中😀.h".encode()),
            b'\xef\xbb\xbf{"Data":{"Includes":[],"Source":"./main.c","PCH":"p.h",'
            b'"ProvidedModule":"","ImportedModules":[],"ImportedHeaderUnits":[]},"Version":"1.0"}',
            doc(b"x" * 65532 + b"\\ud83d\\ude00")]
    bad = [doc(s) for s in (b"", b"a\x00b", b"\\u0000", b"\\ud800", b"\\udc00", b"\xff.h",
                            b"\xc0\x80", b"\xed\xa0\x80", b"\xf4\x90\x80\x80", b"\xe2\x82",
                            b"x" * 65533 + b"\\ud83d\\ude00")]
    bad += [doc(b"x") + b"!", doc(b"x").replace(b"main.c", b"other.c"),
            doc(b"x").replace(b'"Includes"', b'"Source":"main.c","Includes"'),
            doc(b"x").replace(b"1.2", b"2.0"), doc(b"\xf0\x90")[:-4]]
    return good, bad


def records(cert):
    def body(version, *, names=(b"a", b"b"), ref=1, status=0, extra=b""):
        magic = b"SF3C" if cert else b"SF3H"
        header = magic + u32(version) + (ZERO if cert else b"")
        table = u32(len(names)) + b"".join(map(path, names))
        row = u32(0) + u32(0) + (u32(status) if version == 3 else b"")
        row += ZERO * (3 if cert or version >= 2 else 2) + u32(1) + u32(ref)
        return header + table + u32(1) + row + path(extra)

    v = 1 if cert else 2
    good = [body(v), body(v, names=(b"a", b"z" * 4080))]
    bad = [body(v, names=(b"b", b"a")), body(v, names=(b"a", b"a")),
           body(v, names=(b"a", b"b\x00c")), body(v, ref=2), body(v, ref=0xffffffff),
           body(v, extra=b"oops"), body(9)]
    detail = b"SFD1" + u32(0) + u32(2) + path(b"worker") + ZERO * 8 + u32(1) + ZERO
    if cert:
        bad += [body(1, extra=detail), body(3, status=1)]
    else:
        good += [body(1), body(3, status=1), body(2, extra=detail)]
        bad += [body(3, status=2), body(2, extra=detail[:-1])]
    return good, bad


def hint():
    header = b"SF3D" + u32(2) + ZERO
    deps = u32(2) + path(b"main.c") + path(b"file.h")
    return ([header + u32(n) + deps * n for n in (1, 2, 4)],
            [header + u32(5) + deps * 5, header + u32(1) + u32(0),
             header + u32(2) + deps + u32(1) + path(b"a\x00b")])


def manifest():
    header = b"SF3A" + u32(1) + ZERO + u32(1)
    product = digest((b"" if WINDOWS else u64(0)) + ZERO)
    record = header + u32(0) + u32(0) + ZERO + product
    return [record], [record[:-1] + bytes([record[-1] ^ 1]), header + u32(1) + record[48:],
                      header + u32(0) + u32(0xffffffff) + ZERO + product]


def tree():
    def node(name, directory, mode):
        return u64(len(name)) + name + u64(directory) + (b"" if WINDOWS else u64(mode))

    key = digest(node(b"out", 1, 0o700) + node(b"out/a", 0, 0o600) + ZERO)
    header = b"SF3T" + u32(1) + key + u32(2)
    root = path(b"out") + u32(1) + u32(0 if WINDOWS else 0o700)
    leaf = path(b"out/a") + u32(0) + u32(0 if WINDOWS else 0o600) + ZERO
    valid = header + root + leaf
    return [valid], [valid.replace(b"out/a", b"out/."), valid.replace(b"out/a", b"out/b"),
                     header + root + path(b"out/a") + u32(2) + u32(0) + ZERO]


def inflight():
    header = b"SF3I" + u32(1)

    def body(names, count=None):
        names = list(names)
        return (header + u32(len(names) if count is None else count) +
                b"".join(path(name) for name in names))

    good = [body([b"a"]), body([b"a", b"z"]),
            body([b"a", b"out/a", b"out/b"]), body([b"x" * 65536])]
    bad = [body([b"z", b"a"]), body([b"a", b"a"]), body([b"../x"]), body([b""]),
           body([b"a"], count=2), body([], count=0), body([b"a"], count=1000001),
           header + u32(1) + u32(5) + b"ab", body([b"x" * 65537])]
    return good, bad


FORMATS = {"gnu": gnu, "msvc": msvc, "history": lambda: records(False),
           "certificate": lambda: records(True), "hint": hint, "manifest": manifest, "tree": tree,
           "inflight": inflight}


def cases(target):
    good, bad = FORMATS[target]()
    bad.append(good[0][:1])
    if target != "gnu":  # A shorter prerequisite can still be a complete rule.
        bad.append(good[0][:len(good[0]) // 2])
    if target not in ("gnu", "msvc"):
        bad += [good[0][:-1], good[0] + b"\0", b"!" + good[0][1:]]
    return good, bad
