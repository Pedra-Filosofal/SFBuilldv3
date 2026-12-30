#!/usr/bin/env python3
"""Benchmark the engine and compare complete C builds without timing correctness checks."""
import argparse
import hashlib
import json
import os
from pathlib import Path
import platform
import sys
import tempfile

from compare import compare, TOOLS
from masks import sweep, export_profiles
from support import ROOT, compiler, invoke


def positive(s):
    n = int(s)
    if n < 1:
        raise argparse.ArgumentTypeError("expected a positive integer")
    return n


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("suite", choices=["masks", "compare", "all"])
    p.add_argument("--cc", default="gcc", help="GNU-style C compiler")
    p.add_argument("--out", type=Path, default=ROOT / "bench-results")
    p.add_argument("--jobs", type=positive, default=min(4, os.cpu_count() or 1))
    p.add_argument("--repeat", type=positive, default=5, help="samples per case")
    p.add_argument("--seed", type=int, default=31)
    p.add_argument("--tasks", type=positive, default=256, help="engine tasks")
    p.add_argument("--header-bytes", type=positive, default=16, help="bytes per synthetic header")
    p.add_argument("--compile-jobs", type=positive, default=min(4, os.cpu_count() or 1))
    p.add_argument("--units", type=positive, default=12, help="C units besides main")
    p.add_argument("--tools", nargs="+", choices=TOOLS, default=TOOLS)
    p.add_argument("--extra", action="store_true", help="also time SF plan, certificates and verify")
    p.add_argument("--profiles", type=Path, help="compare winners from a masks.json")
    p.add_argument("--smoke", action="store_true", help="test two masks and tiny workloads")
    args = p.parse_args()
    if len(set(args.tools)) != len(args.tools):
        p.error("duplicate tool")
    if args.tasks > 100000 or args.units > 10000:
        p.error("maximum 100000 tasks or 10000 C units")
    if args.profiles and args.suite != "compare":
        p.error("--profiles is only used by compare")
    if args.smoke:
        args.repeat, args.tasks, args.units = 1, 8, 2
    args.cc = compiler(args.cc)
    args.out = args.out.resolve()
    invoke([sys.executable, "tools/amalgamate.py", "--check"], ROOT)
    digest = hashlib.sha256((ROOT / "dist/sf_build_v3.h").read_bytes()).hexdigest()
    version = invoke([args.cc, "--version"], ROOT)[0].stdout.decode(errors="replace").splitlines()[0]
    meta = {k: str(v) if isinstance(v, Path) else v for k, v in vars(args).items()}
    meta.update(platform=platform.platform(), compiler=version, header_sha256=digest)
    profiles = None
    if args.profiles:
        previous = json.loads(args.profiles.read_text(encoding="utf8"))
        if previous["meta"]["header_sha256"] != digest:
            p.error("the header has changed since the mask sweep")
        if previous["rejected"] or len(previous["variants"]) != 32:
            p.error("expected a complete sweep with all 32 masks validated")
        profiles = previous["profiles"]
        args.out.mkdir(exist_ok=True, parents=True)
        export_profiles(args.out, profiles)
    with tempfile.TemporaryDirectory(prefix="sfbench-") as tmp:
        work = Path(tmp).resolve()
        if args.suite in ("masks", "all"):
            profiles = sweep(args, work, meta)
        if args.suite in ("compare", "all"):
            compare(args, work, meta, profiles)


if __name__ == "__main__":
    main()
