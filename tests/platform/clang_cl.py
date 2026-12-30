"""Exercise the C adapter with Zig's bundled Clang in CL mode, llvm-lib and lld-link on Linux."""

import os
from pathlib import Path
import shlex
import shutil
import subprocess as sp
import tempfile

root = Path(__file__).resolve().parents[2]
zig = shutil.which(os.environ.get("ZIG", "zig"))
if not zig:
    raise SystemExit("Set ZIG to a Zig executable with clang, lib and lld-link subcommands")
with tempfile.TemporaryDirectory(prefix="sf-cl-") as tmp:
    d = Path(tmp)
    env = dict(os.environ)
    for name, command in (
        ("CC", "clang --driver-mode=cl --target=x86_64-pc-windows-msvc /Brepro"),
        ("AR", "lib"),
        ("LD", "lld-link /Brepro"),
    ):
        tool = d / name
        text = "#!/bin/sh\nset -eu\n" + shlex.quote(zig) + " " + command + ' "$@"\n'
        if name == "LD":
            # PE cross links on Linux need the executable bit for SF_PROGRAM.
            text += 'for arg do case "$arg" in /OUT:*) chmod +x "${arg#/OUT:}" ;; esac; done\n'
        tool.write_text(text)
        tool.chmod(0o755)
        env["SF_TEST_" + name] = str(tool)
    sp.run(
        [
            "gcc",
            "-std=c11",
            "-O1",
            "-Wall",
            "-Wextra",
            "-Werror",
            "-I",
            root / "dist",
            root / "tests/platform/toolchains.c",
            "-o",
            d / "tools",
        ],
        check=True,
    )
    sp.run([d / "tools", "clang-cl"], cwd=d, env=env, check=True, timeout=60)
