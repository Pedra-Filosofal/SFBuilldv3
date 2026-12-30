"""Shared subprocess and reporting helpers. Requires Python 3.9+."""
from pathlib import Path
import json
import os
import shutil
import statistics
import subprocess
import time

ROOT = Path(__file__).resolve().parents[1]
WIN = os.name == "nt"
EXE = ".exe" if WIN else ""


def invoke(cmd, cwd, env=None, timeout=180):
    start = time.perf_counter_ns()
    proc = subprocess.run(cmd, cwd=cwd, env=env, stdout=subprocess.PIPE,
                          stderr=subprocess.PIPE, timeout=timeout)
    ms = (time.perf_counter_ns() - start) / 1e6
    if proc.returncode:
        detail = (proc.stdout + proc.stderr).decode(errors="replace")
        raise RuntimeError(f"{cmd} exited {proc.returncode}\n{detail[-2500:]}")
    return proc, ms


def compiler(cc):
    name = shutil.which(cc)
    if not name:
        raise ValueError(f"Compiler not found: {cc}")
    return str(Path(name).absolute())


def compile_c(cc, source, binary, defines=()):
    cmd = [cc, "-std=c11", "-O2", "-Wall", "-Wextra", "-Werror", "-I", ROOT / "dist",
           *defines, ROOT / source, "-o", binary]
    if WIN:
        cmd.append("-lpsapi")
    return invoke(cmd, binary.parent)[1]


def summary(series):
    return {"median": statistics.median(series), "min": min(series), "max": max(series),
            "samples": series}


def save(path, results):
    path.parent.mkdir(exist_ok=True, parents=True)
    path.write_text(json.dumps(results, indent=2, ensure_ascii=False, allow_nan=False) + "\n",
                    encoding="utf8")
    print(f"Report: {path}", flush=True)
