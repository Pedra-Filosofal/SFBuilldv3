"""Run SFBuild checks in isolated directories using the current platform."""
import argparse
from collections import Counter
import json
import os
from pathlib import Path
import shutil
import subprocess as sp
import sys
import tempfile

import toolchains

root = Path(__file__).resolve().parents[1]


def compile_test(work, source, cc="gcc", extra=()):
    directory = work / Path(source).stem
    directory.mkdir()
    exe = directory / "check.exe"
    if cc in ("cl", "clang-cl"):
        command = [cc, "/nologo", "/std:c11", "/utf-8", "/D_CRT_SECURE_NO_WARNINGS",
                   "/I", root / "dist", root / source, f"/Fe{exe}"]
    else:
        command = [cc, "-std=c11", "-Wall", "-Wextra", "-Werror", "-I", root / "dist",
                   root / source, "-o", exe]
    command[1:1] = extra
    sp.run(command, cwd=directory, check=True)
    return exe


def symbolic_checks(work, vectors):
    # See factor_two. Only 64 decisions, 64 single-output failures and
    # eight global gate values are needed for arbitrary two-output digests.
    good = 15

    def kernel(x, y, gate):
        return vectors["kernel", x + (y << 6) + (gate << 12)]

    tables = {
        "decision": [kernel(i, good, 3) % 64 for i in range(64)],
        "failure": [kernel(i, good, 3) >> 8 for i in range(64)],
        "gate": [kernel(good, good, i) >> 8 for i in range(8)],
    }
    table = work / "lean_table.h"
    table.write_text("".join(
        f"static const unsigned char lean_{name}[] = {{{','.join(map(str, values))}}};\n"
        for name, values in tables.items()), encoding="ascii")
    sp.run([sys.executable, root / "tests/formal/cbmc/check_core.py", table], check=True, timeout=240)


def equivalence(work):
    """Build the Lean oracle outside the source tree and compare every observation."""
    formal = root / "tests/formal"
    env = dict(os.environ, LEAN_PATH=str(work))
    lean = ["lean", "-DwarningAsError=true"]
    for module in ("Kernel", "Laws", "Composition"):
        sp.run([*lean, "-o", work / (module + ".olean"), module + ".lean"],
               env=env, cwd=formal, check=True)
    proc = sp.run([*lean, "--run", "Vectors.lean"], env=env, cwd=formal,
                  stdout=sp.PIPE, encoding="utf8", timeout=180)
    if proc.returncode:
        sys.exit(proc.stdout)
    expected = {}
    for line in proc.stdout.splitlines():
        family, number, answer = line.split()
        key = family, int(number)
        if key in expected:
            sys.exit(f"Duplicate Lean vector: {key}")
        expected[key] = int(answer)
    counts = Counter(family for family, _ in expected)
    required = dict(kernel=32768, graph=4096, plan=512, projection=512, worker=392,
                    publication=32, cache=512, scope=9, history=64, claim=128,
                    diagnosis=25, clean=9, session=64, release=16, host=256,
                    group=625, impact=8192, native=864, trace=24, wire=300,
                    inflight=1024, inflight_clean=64, inflight_want=8, quarantine=8,
                    later=256)
    if counts != required:
        sys.exit(f"Unexpected Lean domains: {counts}")
    for family, count in required.items():
        if family == "worker":
            # Two rotations, 1..4 slots per worker and only attainable loads.
            ids = (a - 1 + 4*(b - 1) + 16*x + 80*y + rotation
                   for a in range(1, 5) for b in range(1, 5) for x in range(a + 1)
                   for y in range(b + 1) for rotation in (0, 512))
        else:
            ids = range(count)
        for n in ids:
            if (family, n) not in expected:
                sys.exit(f"Missing Lean vector: {family} {n}")
    exe = compile_test(work, "tests/formal/conformance.c")
    queries = "".join(f"{family} {n}\n" for family, n in expected)
    actual = sp.run([exe, "--disposable"], cwd=exe.parent, input=queries, stdout=sp.PIPE,
                    encoding="ascii", check=True, timeout=240).stdout.splitlines()
    if len(actual) != len(expected):
        sys.exit(f"C emitted {len(actual)} rows, expected {len(expected)}")
    errors = []
    for ((family, n), answer), line in zip(expected.items(), actual):
        if line != f"{family} {n} {answer}":
            errors.append(f"Lean: {family} {n} {answer} | C: {line}")
    if errors:
        sys.exit(f"{len(errors)} mismatches\n" + "\n".join(errors[:20]))
    print(f"Lean/C: {len(expected)} vectors OK {dict(counts)}", flush=True)
    symbolic_checks(work, expected)
    if os.environ.get("GITHUB_STEP_SUMMARY"):
        with open(os.environ["GITHUB_STEP_SUMMARY"], "a", encoding="utf8") as summary:
            print("## Equivalência Lean/C", file=summary)
            print("\n🟢 Lean verificou as leis de Kernel, Laws e Composition.", file=summary)
            print("\n🔵 CBMC verificou o núcleo com duas saídas, a seleção entre três workers "
                  "com até quatro slots e um campo de 32 bits em buffer.", file=summary)
            print(f"\n🟡 Lean e C concordaram em {len(expected)} casos de {len(counts)} famílias.",
                  file=summary)
            print("\n⚪ A prova geral de equivalência do motor C continua aberta. "
                  "Consulte os limites por propriedade em tests/formal/README.md.", file=summary)
            print("\n| Família | Casos |\n|---|---:|", file=summary)
            for name, count in counts.items():
                print(f"| {name} | {count} |", file=summary)


def windows_tests(work, cc):
    exe = compile_test(work, "tests/integration/fast.c", cc)
    sp.run([exe], cwd=exe.parent, check=True)
    exe = compile_test(work, "tests/platform/win32.c", cc)
    sp.run([exe], cwd=exe.parent, check=True)
    exe = compile_test(work, "tests/platform/toolchains.c", cc)
    for driver, commands in [("clang-cl", ("clang-cl", "llvm-lib", "lld-link")),
                             ("msvc", ("cl", "lib", "link"))]:
        if cc in ("cl", "clang-cl") and cc != commands[0]:
            continue
        if not all(shutil.which(cmd) for cmd in commands):
            if cc == commands[0]:
                sys.exit(f"Missing tools for {driver}: {', '.join(commands)}")
            print(f"Skipping {driver} (requires {', '.join(commands)})", flush=True)
            continue
        directory = work / driver
        directory.mkdir()
        print(f"Testing {driver}", flush=True)
        sp.run([exe, driver], cwd=directory, check=True, timeout=180)

    if cc in ("cl", "clang-cl"):
        return
    exe = compile_test(work, "examples/hello/build.c", cc)
    shutil.copytree(root / "examples/hello/src", exe.parent / "src")
    env = dict(os.environ, CC="gcc")

    def build(*args, **options):
        return sp.run([exe, *args], cwd=exe.parent, env=env, check=True, timeout=180, **options)

    build("run", "--stats")
    result = build("--json", "--stats", stderr=sp.PIPE)
    stats = json.loads(result.stderr.splitlines()[-1])
    if stats["event"] != "stats" or stats["started"] != 0 or stats["reused"] != 3:
        raise SystemExit(f"Unexpected incremental build: {stats}")
    build("verify")
    build("test", "greeting")
    build("clean")
    print("Windows suite OK (hello reused all three tasks)")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("suite", nargs="?", default="native",
                        choices=("kernel", "native", "formal", "all"))
    parser.add_argument("--cc", default="clang" if sys.platform == "darwin" else "gcc",
                        help="C compiler for the kernel and native tests")
    args = parser.parse_args()
    sp.run([sys.executable, root / "tools/amalgamate.py", "--check"], check=True)
    with tempfile.TemporaryDirectory(prefix="sf3-") as tmp:
        work = Path(tmp).resolve()
        exe = compile_test(work, "tests/kernel.c", args.cc)
        sp.run([exe], cwd=exe.parent, check=True)
        if args.suite in ("native", "all"):
            if os.name == "nt" or sys.platform == "darwin":
                for name in ("arena", "native_paths", "builder", "filesystem", "recipe_time",
                             "limits", "diagnostics"):
                    exe = compile_test(work, f"tests/integration/{name}.c", args.cc)
                    sp.run([exe], cwd=exe.parent, check=True)
                sp.run([sys.executable, root / "tests/cli_ux.py", args.cc], check=True)
            if os.name == "nt":
                windows_tests(work, args.cc)
            elif sys.platform == "darwin":
                for name in ("api", "workers", "certificates", "fast"):
                    exe = compile_test(work, f"tests/integration/{name}.c", args.cc)
                    sp.run([exe], cwd=exe.parent, check=True)
            else:
                sp.run([sys.executable, root / "tests/run.py"], cwd=root, check=True,
                       env=dict(os.environ, CC=args.cc))
        if args.suite in ("formal", "all"):
            toolchains.activate()
            equivalence(work)
            print("Formal suite OK", flush=True)


if __name__ == "__main__":
    main()
