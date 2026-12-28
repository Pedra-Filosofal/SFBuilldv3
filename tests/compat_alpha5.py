"""Check that local history and shared entries cross the alpha.5/alpha.6 boundary."""

import argparse
import hashlib
import json
import os
import subprocess as sp
import tempfile
from pathlib import Path

base = Path(__file__).resolve().parents[1]
parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument(
    "previous", type=Path, help="Extracted alpha.5 directory containing dist/ and tests/"
)
previous = parser.parse_args().previous.resolve()
env = {"PATH": os.environ["PATH"], "CC": "gcc"}
with tempfile.TemporaryDirectory() as tmp:
    root = Path(tmp)
    old, new = [root / x for x in ("old", "new")]
    for src, exe in ((previous, old), (base, new)):
        sp.run(
            [
                "gcc",
                "-std=c11",
                "-O1",
                "-pedantic",
                "-Werror",
                "-Wall",
                "-Wextra",
                "-I" + str(src / "dist"),
                src / "tests/driver.c",
                "-o",
                exe,
            ],
            check=True,
        )
        version = sp.check_output([exe, "--version"], text=True).strip()
        assert version == ("3.0.0-alpha.5" if exe == old else "3.0.0-alpha.6"), version
        print(
            exe.name, version, hashlib.sha256((src / "dist/sf_build_v3.h").read_bytes()).hexdigest()
        )

    def ws(name, x):
        p = root / name
        (p / "src").mkdir(parents=True)
        (p / "src/main.c").write_text('#include "which.h"\nint main(void){return VALUE;}\n')
        (p / "src/which.h").write_text('#include "' + x + '.h"\n')
        for ch in "abc":
            (p / "src" / f"{ch}.h").write_text(f"#define VALUE {ord(ch)}\n")
        return p

    def build(exe, d, x, expected, ro=False):
        argv = [
            exe,
            "--stats",
            "--json",
            "--shared-cache=" + str(root / "store"),
            "--cache-scope=compat",
        ]
        if ro:
            argv.append("--cache-read-only")
        proc = sp.run(argv, check=False, cwd=d, env=env, capture_output=True, text=True)
        assert not proc.returncode, proc.stderr
        q = json.loads(proc.stderr.splitlines()[-1])
        got = tuple(q[k] for k in ["started", "shared_hits", "reused", "commits"])
        rc = sp.run([d / "app"], check=False, cwd=d).returncode
        print(exe.name, d.name, "starts/hits/reuses/commits", got, "exit", rc)
        assert got == expected and rc == ord(x), proc.stderr

    a = ws("A", "a")
    build(old, a, "a", (2, 0, 0, 1))
    build(new, a, "a", (0, 0, 2, 0))
    b = ws("B", "b")
    build(old, b, "b", (2, 0, 0, 1))
    (hint,) = list((root / "store/sf3-v1/deps").iterdir())
    assert int.from_bytes(hint.read_bytes()[40:44], "little") == 1
    build(new, ws("newest", "b"), "b", (0, 2, 0, 1), True)
    build(new, ws("older", "a"), "a", (1, 1, 0, 1), True)
    c = ws("C", "c")
    build(new, c, "c", (2, 0, 0, 1))
    assert int.from_bytes(hint.read_bytes()[40:44], "little") == 1
    build(old, c, "c", (0, 0, 2, 0))
    build(old, ws("previous-reader", "c"), "c", (0, 2, 0, 1), True)
    print("Bidirectional alpha.5 and alpha.6 history and cache compatibility OK")

    # Alpha 5 has no fine-grained debug data for the reader.
    def query(d):
        return [
            json.loads(line)
            for line in sp.check_output([new, "provenance"], cwd=d, env=env, text=True).splitlines()
        ]

    assert all(q["origin"] == "unknown" and q["predicted_current"] for q in query(a))
    sp.run([new, "certify", "--", "alpha5.sf3c"], cwd=a, env=env, check=True)
    sp.run([new, "check-certificate", "--", "alpha5.sf3c"], cwd=a, env=env, check=True)
    (a / "src/a.h").write_text("#define VALUE 55\n")
    assert query(a)[0]["coordinate"] == "action"
    sp.run([new, "build"], cwd=a, env=env, check=True)
    assert all(q["origin"] == "local" for q in query(a))
    assert (
        json.loads(
            sp.check_output(
                [old, "--json", "--stats"], cwd=a, env=env, stderr=sp.STDOUT, text=True
            ).splitlines()[-1]
        )["reused"]
        == 2
    )
    print("Legacy issuance, generic fallback and old reader of SFD1 OK")
