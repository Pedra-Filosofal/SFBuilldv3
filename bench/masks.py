"""Enumerate compile-time engine choices and reject divergent variants before timing."""
from concurrent.futures import ThreadPoolExecutor
from itertools import product
import hashlib
import json
import math
import os
import random
import shutil
import subprocess

from support import EXE, compile_c, invoke, save, summary

REFERENCE = (0, 0)
MASKS = list(product(range(8), range(4)))


def flags(pair):
    s, r = pair
    return [f"-DSF_BUILD_SEARCH_MASK={s}", f"-DSF_BUILD_REDUCTION_MASK={r}"]


def compile_all(cc, folder, pairs, parallel):
    def make(pair):
        binary = folder / ("engine-%d-%d%s" % (*pair, EXE))
        try:
            compile_c(cc, "bench/engine.c", binary, flags(pair))
            return pair, binary, None
        except (RuntimeError, subprocess.TimeoutExpired) as error:
            return pair, None, str(error)
    with ThreadPoolExecutor(max_workers=parallel) as pool:
        return list(pool.map(make, pairs))


def fixture(d, count, size):
    inc = d / "src/sdk/include"
    inc.mkdir(parents=True)
    for i in range(1, 49):
        (inc / f"h{i:02}").write_bytes(bytes([i]) * size)
    for i in range(count):
        (d / f"src/unit{i}").write_bytes(f"{i:06}".encode())


def check_outputs(d, count):
    # Independent oracle, no use of SFBuild's depfile, hash or cache implementation.
    headers = b"".join((d / f"src/sdk/include/h{i:02}").read_bytes() for i in range(1, 49))
    for i in range(count):
        expected = (d / f"src/unit{i}").read_bytes() + headers
        if (d / f"out/unit{i}").read_bytes() != expected:
            raise ValueError(f"stale or incorrect product {i}")


def execute(d, binaries, pair, mode, count, jobs, expected, trace=False):
    cmd = [binaries[pair], binaries[REFERENCE], mode, str(count),
           "trace" if trace else "measure", str(jobs)]
    proc, _ = invoke(cmd, d, timeout=600)
    lines = proc.stdout.splitlines()
    row = json.loads(lines.pop())
    if (row["search"], row["reduction"]) != pair:
        raise ValueError("wrong binary for mask")
    got = tuple(row[k] for k in ("result", "started", "reused", "restored", "pending", "commits"))
    if got != expected:
        raise ValueError(f"{mode} expected {expected}, got {got}\n{lines[-5:]}")
    if row["ms"] <= 0 or row["rss"] <= 0:
        raise ValueError("missing timing or memory sample")
    if row["read"] < 0:
        row["read"] = None
    return row, lines


def oracle(d, binaries, pair):
    # Recreate the same path, not just the same files. CWD is an action input.
    d.mkdir()
    try:
        fixture(d, 3, 5)
        history = d / "state/history.sf3"
        signatures = {}

        def step(label, mode, expected):
            _, lines = execute(d, binaries, pair, mode, 3, 1, expected, trace=True)
            check_outputs(d, 3)
            signatures[label] = dict(history=hashlib.sha256(history.read_bytes()).hexdigest(),
                                     trace=hashlib.sha256(b"\n".join(lines)).hexdigest())

        full = (1, 3, 0, 0, 0, 1)
        hit = (0, 0, 3, 0, 0, 0)
        step("clean", "cache", full)
        step("reuse", "normal", hit)
        (d / "out/unit1").unlink()
        step("restore", "cache", (1, 0, 2, 1, 0, 0))
        (d / "out/unit2").write_bytes(b"broken")
        step("tampered", "normal", (1, 1, 2, 0, 0, 1))
        path = d / "src/unit0"
        st = path.stat()
        path.write_bytes(b"999999")
        os.utime(path, ns=(st.st_atime_ns, st.st_mtime_ns))
        step("same-mtime", "partial", (1, 1, 0, 0, 0, 1))
        (d / "src/sdk/include/h48").write_bytes(b"other")
        step("discovery", "fast", full)
        step("fast-reuse", "fast", hit)
        step("strict-plan", "plan", (2, 0, 0, 0, 3, 0))
        step("strict", "normal", full)
        # A clean rebuild must reach the same canonical checkpoint.
        previous = history.read_bytes()
        shutil.rmtree(d / "state")
        shutil.rmtree(d / "out")
        step("fresh", "normal", full)
        if history.read_bytes() != previous:
            raise ValueError("incremental and clean checkpoints differ")
        history.write_bytes(previous[:-1] + bytes([previous[-1] ^ 1]))
        step("bad-checksum", "normal", (-1, 0, 0, 0, 0, 0))
        return signatures
    finally:
        shutil.rmtree(d)


def rank(valid):
    # Scale each workload independently before giving it equal weight.
    metrics = ("ms", "rss")
    modes = next(iter(valid.values())).keys()
    best = {(mode, k): min(rows[mode][k]["median"] for rows in valid.values())
            for mode in modes for k in metrics}
    scores = {}
    for name, rows in valid.items():
        t, m = (math.exp(sum(math.log(rows[mode][k]["median"] / best[mode, k])
                              for mode in modes) / len(modes)) for k in metrics)
        scores[name] = dict(velocity=t, memory=m, balanced=math.sqrt(t * m))
    winners = {}
    for profile in ("balanced", "memory", "velocity"):
        name = min(scores, key=lambda n: (scores[n][profile], scores[n]["balanced"], n))
        winners[profile] = {"mask": name, "flags": flags(tuple(map(int, name.split(",")))),
                            "score": scores[name][profile]}
    return scores, winners


def export_profiles(folder, profiles):
    for name in ("balanced", "memory", "velocity"):
        pair = tuple(map(int, profiles[name]["mask"].split(",")))
        if pair not in MASKS:
            raise ValueError(f"invalid {name} mask")
        (folder / f"sf_{name}.h").write_text(
            "/* Local tuning result. Include before sf_build_v3.h. */\n"
            f"#define SF_BUILD_SEARCH_MASK {pair[0]}\n"
            f"#define SF_BUILD_REDUCTION_MASK {pair[1]}\n", encoding="ascii")


def sweep(args, work, meta):
    pairs = [REFERENCE, (7, 3)] if args.smoke else MASKS
    print(f"Compiling {len(pairs)} variants...", flush=True)
    compiled = compile_all(args.cc, work, pairs, args.compile_jobs)
    binaries = {p: exe for p, exe, err in compiled if not err}
    rejected = {"%d,%d" % p: err for p, _, err in compiled if err}
    report = dict(meta=meta, rejected=rejected, variants={})
    if REFERENCE not in binaries:
        raise RuntimeError(rejected["0,0"])
    reference = None
    survivors = []
    for pair in pairs:
        if pair not in binaries:
            continue
        try:
            paths = oracle(work / "oracle", binaries, pair)
            if pair == REFERENCE:
                reference = report["oracle"] = paths
            elif paths != reference:
                raise ValueError("diverged at " + next(k for k in paths if paths[k] != reference[k]))
            survivors.append(pair)
        except (RuntimeError, OSError, ValueError, subprocess.TimeoutExpired) as error:
            if pair == REFERENCE:
                raise
            rejected["%d,%d" % pair] = str(error)
        print(f"Gate {pair}: {'pass' if pair in survivors else 'REJECT'}", flush=True)
    d = work / "hot"
    n = args.tasks
    fixture(d, n, args.header_bytes)
    execute(d, binaries, REFERENCE, "normal", n, args.jobs, (1, n, 0, 0, 0, 1))
    check_outputs(d, n)
    rng = random.Random(args.seed)
    modes = ("normal", "fast", "plan", "edit")
    raw = {pair: {mode: [] for mode in modes} for pair in survivors}
    counter = 0
    for run in range(args.repeat + 1):
        order = [(p, m) for p in survivors for m in modes]
        rng.shuffle(order)
        for pair, mode in order:
            if pair not in survivors:
                continue
            edit = mode == "edit"
            if edit:
                counter += 1
                (d / "src/unit0").write_bytes(f"x{counter:06}".encode())
            expected = (1, 1, n - 1, 0, 0, 1) if edit else (0, 0, n, 0, 0, 0)
            try:
                row, _ = execute(d, binaries, pair, "normal" if edit else mode, n, args.jobs, expected)
                if edit:
                    check_outputs(d, n)
                if run:
                    raw[pair][mode].append(row)
            except (RuntimeError, OSError, ValueError, subprocess.TimeoutExpired) as error:
                if pair == REFERENCE:
                    raise
                rejected["%d,%d" % pair] = str(error)
                survivors.remove(pair)
                # Never let one faulty candidate seed the measurements of the others.
                shutil.rmtree(d)
                fixture(d, n, args.header_bytes)
                execute(d, binaries, REFERENCE, "normal", n, args.jobs, (1, n, 0, 0, 0, 1))
                check_outputs(d, n)
        print(f"Masks round {run}/{args.repeat} (0 = warmup)", flush=True)
    check_outputs(d, n)
    for pair in survivors:
        report["variants"]["%d,%d" % pair] = {
            mode: {k: summary([row[k] for row in rows]) if all(row[k] is not None for row in rows)
                   else None for k in ("ms", "rss", "read")}
            for mode, rows in raw[pair].items()}
    scores, winners = rank(report["variants"])
    report.update(scores=scores, profiles=winners)
    save(args.out / "masks.json", report)
    for profile, result in winners.items():
        print(f"{profile:10} {result['mask']}   score {result['score']:.4f}")
    if rejected:
        raise RuntimeError(f"{len(rejected)} rejected masks, see masks.json")
    if not args.smoke:
        export_profiles(args.out, winners)
    return winners
