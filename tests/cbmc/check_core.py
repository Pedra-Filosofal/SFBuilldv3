"""Check V3's actual pure core without including the MinGW system headers."""
from pathlib import Path
import subprocess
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
with tempfile.TemporaryDirectory(prefix="sf3-cbmc-") as tmp:
    unit = Path(tmp) / "core.c"
    unit.write_text(prefix + types + core.replace("#include <string.h>", "") + body,
                    encoding="utf8")
    result = subprocess.run(["cbmc", "--gcc", "--function", "main", "--unwind", "33",
                             "--unwinding-assertions", unit], stdout=subprocess.PIPE)
    lines = result.stdout.decode(errors="replace").splitlines()
    print("\n".join(lines if result.returncode else lines[-2:]))
    raise SystemExit(result.returncode)
