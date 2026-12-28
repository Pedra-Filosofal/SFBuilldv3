"""Check the V3 kernel and optionally run the native Windows regression tests."""
import argparse
import json
import os
from pathlib import Path
import shutil
import subprocess as sp
import sys
import tempfile

root = Path(__file__).resolve().parents[1]


def compile_test(work, source):
    directory = work / Path(source).stem
    directory.mkdir()
    exe = directory / "check.exe"
    sp.run(["gcc", "-std=c11", "-Wall", "-Wextra", "-Werror", "-I", root / "dist",
            root / source, "-o", exe], cwd=directory, check=True)
    return exe


def windows_tests(work):
    exe = compile_test(work, "tests/win32.c")
    sp.run([exe], cwd=exe.parent, check=True)
    exe = compile_test(work, "tests/toolchains.c")
    for driver, commands in [("clang-cl", ("clang-cl", "llvm-lib", "lld-link")),
                             ("msvc", ("cl", "lib", "link"))]:
        if not all(shutil.which(cmd) for cmd in commands):
            print(f"Skipping {driver} (requires {', '.join(commands)})", flush=True)
            continue
        directory = work / driver
        directory.mkdir()
        print(f"Testing {driver}", flush=True)
        sp.run([exe, driver], cwd=directory, check=True, timeout=180)

    exe = compile_test(work, "examples/hello/build.c")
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
    build("clean")
    print("Windows suite OK (hello reused all three tasks)")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--windows", action="store_true")
    args = parser.parse_args()
    sp.run([sys.executable, root / "tools/amalgamate.py", "--check"], check=True)
    sp.run(["lean", root / "tests/formal/Kernel.lean"], check=True)
    sp.run([sys.executable, root / "tests/cbmc/check_core.py"], check=True)
    with tempfile.TemporaryDirectory(prefix="sf3-") as tmp:
        work = Path(tmp)
        exe = compile_test(work, "tests/v3/kernel.c")
        sp.run([exe], cwd=exe.parent, check=True)
        print("Formal suite OK", flush=True)
        if args.windows:
            windows_tests(work)


if __name__ == "__main__":
    main()
