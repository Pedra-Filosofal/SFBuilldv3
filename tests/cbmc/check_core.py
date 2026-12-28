"""Check V3's core, wire fields and dispatch without the MinGW headers."""
from pathlib import Path
import subprocess
import sys
import tempfile

here = Path(__file__).resolve().parent
src = here.parents[1] / "src"
api = (src / "api.inc").read_text(encoding="utf8")
types = api[api.index("typedef enum { SF_ERROR"):api.index("SF_FpDiag sf_decide(")]
core = (src / "core.inc").read_text(encoding="utf8")
prefix = """
typedef _Bool bool;
typedef __SIZE_TYPE__ size_t;
#define NULL ((void *)0)
/* Only the sign of memcmp is specified. Avoid CBMC's MinGW headers. */
int memcmp(const void *x, const void *y, size_t n) {
    const unsigned char *a = x, *b = y;
    for (size_t i = 0; i < n; ++i)
        if (a[i] != b[i])
            return (int)a[i] - (int)b[i];
    return 0;
}
"""
body = (here / "core_harness.c").read_text(encoding="utf8")
if len(sys.argv) == 2:
    # Generated from the proved two-output factorization in Laws.lean.
    prefix += "#define LEAN_ORACLE 1\n" + Path(sys.argv[1]).read_text(encoding="ascii")
elif len(sys.argv) != 1:
    raise SystemExit("usage: check_core.py [lean_table.h]")


def check(unit, code, unwind, *options):
    print(f"CBMC {unit.stem}", flush=True)
    unit.write_text(code, encoding="utf8")
    result = subprocess.run(["cbmc", "--gcc", "--function", "main", "--unwind", str(unwind),
                             "--unwinding-assertions", *options, unit], stdout=subprocess.PIPE)
    lines = result.stdout.decode(errors="replace").splitlines()
    print("\n".join(lines if result.returncode else lines[-2:]))
    if result.returncode:
        raise SystemExit(result.returncode)


def section(source, start, stop):
    at = source.index(start)
    return source[at:source.index(stop, at)] + "\n"


def boundaries():
    wire = (src / "wire.inc").read_text(encoding="utf8")
    dist = (src / "distributed.inc").read_text(encoding="utf8")
    # Keep production structs, bounds and buffer operations. The harness
    # asserts that these single-field operations never refill or flush.
    return """
typedef _Bool bool;
typedef __SIZE_TYPE__ size_t;
typedef __UINT32_TYPE__ uint32_t;
typedef __UINT64_TYPE__ uint64_t;
typedef int FILE, sf_priv_Hash;
#define SIZE_MAX ((size_t)-1)
#define true 1
#define false 0
static size_t no_io(void) {
    __CPROVER_assert(0, "unexpected buffer I/O");
    return 0;
}
#define fread(...) no_io()
#define fwrite(...) no_io()
#define sf_priv_hash_add(...) no_io()
void *memcpy(void *dest, const void *src, size_t n) {
    for (size_t i = 0; i < n; i++)
        ((unsigned char *)dest)[i] = ((const unsigned char *)src)[i];
    return dest;
}
""" + "".join([
        section(wire, "typedef struct {", "static bool sfz_wire_begin"),
        section(wire, "#ifndef SFZ_CHECKPOINT_LIMIT", "static bool sfz_writer_done"),
        section(wire, "static bool sfz_get32(", "static char *sfz_getpath"),
        section(wire, "static void sfz_write32(", "static void sfz_writepath"),
        section(api, "typedef struct {\n    const char *host; /* NULL = local", "/* Authorize only"),
        section(dist, "static size_t sfz_choose_worker(", "static char *sfz_ticket("),
        (here / "boundary_harness.c").read_text(encoding="utf8"),
    ])


with tempfile.TemporaryDirectory(prefix="sf3-cbmc-") as tmp:
    # A field already in the buffer needs at most one transfer. Unwinding
    # assertions require CBMC to prove that the loops actually stop there.
    check(Path(tmp) / "boundary.c", boundaries(), 5,
          "--unwindset", "sfz_take.0:2,sfz_write.0:2")
    check(Path(tmp) / "core.c", prefix + types + core.replace("#include <string.h>", "") + body, 33)
