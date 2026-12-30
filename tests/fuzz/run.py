#!/usr/bin/env python3
"""Replay parser contracts, then mutate each format with libFuzzer and ASan/UBSan."""
import argparse
import os
from pathlib import Path
import subprocess as sp
import sys
import tempfile

from seeds import FORMATS, cases

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[1]


def compile_harness(cc, work):
    exe = work / ("parsers.exe" if os.name == "nt" else "parsers")
    cmd = [cc, "-std=c11", "-O1", "-g", "-Wall", "-Wextra", "-Werror",
           "-fno-omit-frame-pointer", "-fno-sanitize-recover=all",
           "-I", ROOT / "dist", HERE / "parsers.c", "-o", exe]
    if os.name == "nt":
        # LLVM-MinGW ships the runtime but its driver rejects -fsanitize=fuzzer.
        resource = Path(sp.check_output([cc, "-print-resource-dir"], text=True).strip())
        rt = resource / "lib/windows/libclang_rt.fuzzer-x86_64.a"
        cmd += ["-fsanitize=address,undefined",
                "-fsanitize-coverage=inline-8bit-counters,pc-table,trace-cmp", rt, "-lstdc++"]
    else:
        cmd += ["-fsanitize=fuzzer,address,undefined"]
    sp.run(cmd, check=True)
    return exe


def run_target(args, target, exe, work):
    base = work / target
    base.mkdir()
    env = dict(os.environ, SF_FUZZ_TARGET=target)
    env.pop("SF_FUZZ_EXPECT", None)
    leaks = int(sys.platform.startswith("linux"))
    env.setdefault("ASAN_OPTIONS", f"detect_leaks={leaks}:halt_on_error=1")
    env.setdefault("UBSAN_OPTIONS", "halt_on_error=1:print_stacktrace=1")
    output = args.output.resolve() / target
    output.mkdir(parents=True, exist_ok=True)

    def invoke(options, expected=None):
        child = env if not expected else dict(env, SF_FUZZ_EXPECT=expected)
        cmd = [exe, f"-seed={args.seed}", "-timeout=10", "-rss_limit_mb=1024",
               f"-artifact_prefix={output}{os.sep}", *options]
        proc = sp.run(cmd, cwd=base, env=child, stdout=sp.PIPE, stderr=sp.STDOUT)
        text = proc.stdout.decode(errors="replace")
        if proc.returncode:
            print(text, file=sys.stderr)
            raise SystemExit(f"{target} ({expected or 'mutations'}) failed, see {output}")
        return text

    if args.replay:
        invoke(["-runs=1", args.replay.resolve()])
        print(f"{target}: replay OK")
        return

    good, bad = cases(target)
    seeds = base / "seeds"
    seeds.mkdir()
    total = 0
    for expected, samples in (("accept", good), ("reject", bad)):
        files = []
        for i, sample in enumerate(samples):
            name = seeds / f"{expected}-{i}"
            name.write_bytes(sample)
            files.append(name)
        invoke(["-runs=1", *files], expected)
        total += len(files)
        if expected == "accept" and target not in ("gnu", "msvc"):
            invoke(["-runs=1", *files], "bad-checksum")
            total += len(files)
    print(f"{target}: {total} contracts OK", flush=True)
    if args.runs:
        corpus = output / "corpus" if args.keep_corpus else base / "corpus"
        corpus.mkdir(exist_ok=True)
        log = invoke([f"-runs={args.runs}", "-max_len=131072", "-print_final_stats=1",
                      corpus, seeds])
        summary = next((s for s in log.splitlines() if "DONE" in s), None)
        if not summary:
            raise SystemExit(f"{target}: missing libFuzzer summary\n{log[-1200:]}")
        print(f"{target}: {summary}", flush=True)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cc", default="clang")
    parser.add_argument("--target", choices=FORMATS)
    parser.add_argument("--runs", type=int, default=5000, help="iterations per format, 0 for contracts only")
    parser.add_argument("--seed", type=int, default=31)
    parser.add_argument("--output", type=Path, default=ROOT / ".tmp-fuzz")
    parser.add_argument("--keep-corpus", action="store_true")
    parser.add_argument("--replay", type=Path, help="replay one libFuzzer artifact with --target")
    args = parser.parse_args()
    if args.runs < 0 or not 0 < args.seed <= 0xffffffff:
        parser.error("use a nonnegative run count and a positive 32-bit seed")
    if args.replay and (not args.target or not args.replay.is_file() or args.replay.stat().st_size > 131072):
        parser.error("--replay requires --target and a file of at most 131072 bytes")
    sp.run([sys.executable, ROOT / "tools/amalgamate.py", "--check"], check=True)
    with tempfile.TemporaryDirectory(prefix="sf3-fuzz-") as tmp:
        work = Path(tmp)
        exe = compile_harness(args.cc, work)
        for target in ([args.target] if args.target else FORMATS):
            run_target(args, target, exe, work)


if __name__ == "__main__":
    main()
