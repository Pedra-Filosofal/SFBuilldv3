#!/usr/bin/env python3
"""Reproducible stateful tests of the real SFBuild scheduler in disposable workspaces."""
import argparse
import json
import os
from pathlib import Path
import random
import shutil
import subprocess as sp
import sys
import tempfile
import time

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[1]
INITIAL = {"a": "A", "b": "B", "selector": "a", "left": "L", "right": "R"}


def workspace(d):
    (d / "src").mkdir(parents=True)
    for name, text in INITIAL.items():
        (d / "src" / name).write_bytes(text.encode())
    return d


def expected(d, flavor="R", wide=True):
    src = d / "src"
    header = (src / (src / "selector").read_text()).read_bytes()
    left = header + (src / "left").read_bytes()
    right = flavor.encode() + (src / "right").read_bytes()
    joined = b"J" + left + (right if wide else header)
    return {"p": left, "q": header, "right": right, "join": joined, "final": b"F" + joined + header}


def snapshot(d):
    return {p.name: p.read_bytes() for p in (d / "out").iterdir() if p.is_file()}


def state(d):
    return snapshot(d), (d / "db/history.sf3").read_bytes()


def settled(d):
    leftovers = [p for p in d.rglob("*") if ".sf-tmp." in p.name]
    assert not leftovers, leftovers


def launch(d, *, flavor="R", wide=True, mode="build", jobs=1, target="", cache=False,
           store=None, point="", nth=0, marker=""):
    cmd = [driver, worker, flavor, str(int(wide)), mode, str(jobs), target, str(int(cache)),
           store.as_posix() if store else "", point, str(nth), marker]
    return sp.Popen(cmd, cwd=d, text=True, stdout=sp.PIPE, stderr=sp.PIPE)


def result(child, failure=False):
    try:
        out, err = child.communicate(timeout=60)
    except sp.TimeoutExpired:
        child.kill()
        child.communicate()
        raise
    assert child.returncode == int(failure) and out, (child.args, child.returncode, out, err)
    report = json.loads(out)
    assert (report["result"] == -1) == failure, (child.args, report, err)
    if failure:
        assert report["errors"] and not report["commits"], (child.args, report, err)
    else:
        assert not report["errors"] and not report["failed"], (child.args, report, err)
    return report, err


def build(d, **kwargs):
    return result(launch(d, **kwargs))[0]


def reusable(d, **kwargs):
    before = state(d)
    report = build(d, **kwargs)
    assert report["result"] == 0 and not report["started"] and not report["commits"], report
    assert state(d) == before
    settled(d)


def differential(base, seed, rounds):
    rng = random.Random(seed)
    d = workspace(base / "incremental")
    flavor, wide = "R", True
    build(d, cache=True)
    edits = ("left", "right", "active", "inactive", "selector", "flag", "edge", "remove",
             "damage", "noop", "restore-time", "revert")
    order = []
    for i in range(rounds):
        if not order:
            order = list(edits)
            rng.shuffle(order)
        edit = order.pop()
        name = edit
        src = d / "src"
        if edit == "flag":
            flavor = "X" if flavor == "R" else "R"
        elif edit == "edge":
            wide = not wide
        elif edit in ("damage", "remove"):
            name = rng.choice(sorted(snapshot(d)))
            path = d / "out" / name
            if edit == "damage":
                path.write_bytes(b"broken")
            else:
                path.unlink()
        elif edit == "selector":
            path = src / edit
            path.write_bytes(b"b" if path.read_bytes() == b"a" else b"a")
        elif edit != "noop":
            if edit in ("active", "inactive"):
                selected = (src / "selector").read_text()
                name = selected if edit == "active" else ("b" if selected == "a" else "a")
            elif edit in ("restore-time", "revert"):
                name = rng.choice(["left", "right", "a", "b"])
            path = src / name
            stamp = path.stat().st_mtime_ns
            data = INITIAL[name] if edit == "revert" else f"{i}-{rng.randrange(100000)}"
            path.write_bytes(data.encode())
            if edit == "restore-time":
                os.utime(path, ns=(stamp, stamp))

        # Each control build starts with only the current sources, no history or cache.
        clean = base / f"clean-{i}"
        shutil.copytree(src, clean / "src")
        opts = dict(flavor=flavor, wide=wide)
        jobs = rng.choice([1, 2, 4])
        fast = i % 3 == 0
        target = rng.choice(["q", "right", "join", "final"])
        cache = bool(rng.getrandbits(1))
        try:
            oracle = expected(d, **opts)
            assert build(clean, **opts)["started"] == 4 and snapshot(clean) == oracle
            # Check the demanded closure before a subsequent full build can hide a stale result.
            partial = dict(**opts, jobs=jobs, target="out/" + target,
                           mode="fast" if fast else "build", cache=cache and not fast)
            plan = state(d)
            predicted = build(d, **opts, mode="plan", target=partial["target"])
            assert state(d) == plan
            report = build(d, **partial)
            assert not fast or not report["accepts"]
            closure = {"q": {"p", "q"}, "right": {"right"},
                       "join": {"p", "q", "join"}, "final": {"p", "q", "join", "final"}}[target]
            if wide and "join" in closure:
                closure.add("right")
            if predicted["result"] == 0:
                assert all(plan[0].get(k) == oracle[k] for k in closure), (predicted, plan[0], oracle)
            got = snapshot(d)
            assert all(got[k] == oracle[k] for k in closure), (report, got, oracle)
            reusable(d, **partial)
            mode = "verify" if i % 12 == 11 else "build"
            full = build(d, **opts, jobs=jobs, mode=mode, cache=cache)
            assert full["accepts"] == (2 if mode == "verify" else 1), full
            assert snapshot(d) == oracle, (full, snapshot(d), oracle)
            reusable(d, **opts)
        except Exception:
            print(f"seed={seed} round={i+1} edit={edit}/{name} target={target} fast={fast} "
                  f"jobs={jobs} cache={cache} {opts}", file=sys.stderr)
            raise
    print(f"Differential: {rounds} transitions vs clean builds and independent byte oracle (seed {seed})")


def faults(base):
    d = workspace(base / "faults")
    build(d)
    counts = build(d, mode="verify")["calls"]
    # Enumerate actual calls on a full, two-pass replacement. One failure per
    # run. Each successful retry becomes the next round's known-good state.
    for point, count in counts.items():
        if point == "alloc":
            continue
        assert count > 0, (point, counts)
        for nth in range(1, count + 1):
            before = state(d)
            (d / "src/left").write_text(f"{point}-{nth}")
            try:
                q, err = result(launch(d, point=point, nth=nth, mode="verify"), failure=True)
                assert q["injected"] and not q["warnings"], (q, err)
                if point == "wait":
                    assert q["failed"] == 1 and "cannot collect child process status" in err, (q, err)
                assert state(d) == before, (q, err)
                settled(d)
                assert build(d, jobs=2)["commits"] == 1
                assert snapshot(d) == expected(d)
                reusable(d)
            except Exception:
                print(f"Failure sweep: {point} {nth}/{count}", file=sys.stderr)
                raise
        print(f"Faults: {point} x {count} rollback, retry and reuse OK", flush=True)
    # OOM is fatal by contract. Exercise only the initial allocation, before publication.
    before = state(d)
    p = launch(d, point="alloc", nth=1)
    out, err = p.communicate(timeout=30)
    assert p.returncode == 1 and "out of memory" in err and not out, (p.returncode, out, err)
    assert state(d) == before
    reusable(d)
    (d / "fail-worker").touch()
    result(launch(d, mode="rebuild", jobs=2), failure=True)
    assert state(d) == before
    (d / "fail-worker").unlink()
    reusable(d)
    print("Faults: initial OOM and independent commands failing after staging OK")

    # Cancel just before commit and lose one backup rename during rollback.
    # The warning must identify both the surviving backup and its destination.
    before = state(d)
    (d / "src/a").write_text("new-header")
    (d / "src/right").write_text("new-right")
    for nth in range(1, len(before[0]) + 1):
        q, err = result(launch(d, mode="rollback", nth=nth), failure=True)
        assert q["injected"] and q["warnings"] == 1, (q, err)
        assert (d / "db/history.sf3").read_bytes() == before[1]
        backup, = d.rglob("*.sf-tmp.*")
        current = snapshot(d)
        changed, = (name for name in before[0] if current[name] != before[0][name])
        assert backup.read_bytes() == before[0][changed]
        assert backup.name in err and f"manual recovery required for out/{changed}" in err, err
        backup.replace(d / "out" / changed)
        assert state(d) == before
    build(d)
    assert snapshot(d) == expected(d)
    reusable(d)
    print("Rollback faults: all five backups preserved, identified and recovered OK")


def wait_for(paths, children):
    deadline = time.monotonic() + 25
    while not all(p.exists() for p in paths):
        for child in children:
            if child.poll() is not None:
                raise AssertionError((child.args, child.communicate()))
        if time.monotonic() >= deadline:
            raise AssertionError(("gate timed out", [p for p in paths if not p.exists()]))
        time.sleep(0.01)


def concurrent(base):
    from contextlib import ExitStack

    # The first session holds the state lock while two independent workers
    # stage outputs. Start contenders only once that overlap is established.
    d = workspace(base / "lock")
    (d / "gate").touch()
    with ExitStack() as stack:
        children = [stack.enter_context(launch(d, jobs=2))]
        try:
            wait_for([d / "ready-pair", d / "ready-R"], children)
            markers = [d / f"entry-{i}" for i in range(3)]
            for p in markers:
                children.append(stack.enter_context(launch(d, jobs=2, marker=p.name)))
            wait_for(markers, children)
        finally:
            (d / "release").touch()
        reports = [result(child)[0] for child in children]
    assert reports[0]["peak"] == 2 and reports[0]["started"] == 4, reports
    assert sum(q["commits"] for q in reports) == 1, reports
    assert all(q["reused"] == 4 and not q["started"] for q in reports[1:]), reports
    assert snapshot(d) == expected(d)
    reusable(d)
    print("Lock: two staged siblings, four sessions, a single commit and twelve reuses OK")

    # Both normal and fast see the old input at dispatch. Mutate it after
    # the worker has read it but before it returns its staged output.
    for fast in (False, True):
        d = workspace(base / ("fast-race" if fast else "normal-race"))
        build(d)
        before = state(d)
        (d / "src/left").write_text("during")
        staged = expected(d)
        (d / "gate").touch()
        with launch(d, mode="fast" if fast else "build", jobs=2) as child:
            try:
                wait_for([d / "ready-pair"], [child])
                (d / "src/left").write_text("after")
            finally:
                (d / "release").touch()
            report, err = result(child, failure=not fast)
        if fast:
            assert report["commits"] == 1 and not report["accepts"], report
            assert snapshot(d) == staged
        else:
            assert "acceptance" in err and state(d) == before, (report, err)
        settled(d)
        assert build(d)["started"] > 0 and snapshot(d) == expected(d)
        reusable(d)
    print("Concurrent edit: normal rollback and provisional fast output repaired by normal build OK")

    store = base / "store"
    writers = [workspace(base / f"publisher-{i}") for i in range(3)]
    with ExitStack() as stack:
        children = []
        try:
            for d in writers:
                (d / "gate").touch()
                children.append(stack.enter_context(launch(d, mode="rebuild", jobs=2, store=store)))
            wait_for([d / name for d in writers for name in ("ready-pair", "ready-R")], children)
        finally:
            for d in writers:
                (d / "release").touch()
        for d, child in zip(writers, children):
            report, err = result(child)
            assert not report["warnings"] and snapshot(d) == expected(d), (report, err)
    fresh = workspace(base / "reader")
    report = build(fresh, store=store, jobs=2)
    assert report["shared"] == 4 and not report["started"], report
    assert snapshot(fresh) == expected(fresh)
    settled(store)
    reusable(fresh, store=store)
    print("Shared cache: three publishers and fresh reader with four validated hits OK")


def main():
    global driver, worker
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cc", default=os.environ.get("CC", "gcc"))
    parser.add_argument("--sanitize", action="store_true", help="instrument the engine with ASan and UBSan")
    parser.add_argument("--suite", choices=("all", "diff", "concurrent", "faults"), default="all")
    parser.add_argument("--seed", type=int, default=31)
    parser.add_argument("--rounds", type=int, default=24)
    parser.add_argument("--baseline", action="store_true", help="disable optimizations (0,0)")
    args = parser.parse_args()
    if args.rounds < 1:
        parser.error("--rounds must be positive")
    cl = args.cc in ("cl", "clang-cl")
    if cl and args.sanitize:
        parser.error("use Clang in GNU driver mode with --sanitize")
    flags = [] if cl else ["-O1", "-g"]
    if args.baseline:
        flags.append(("/D" if cl else "-D") + "SF_BUILD_OPT_PROFILE=SF_BUILD_OPT_BASELINE")
    if args.sanitize:
        flags += ["-fsanitize=address,undefined", "-fno-sanitize-recover=all", "-fno-omit-frame-pointer"]
    sys.path.insert(0, str(ROOT / "tools"))
    from check import compile_test
    sp.run([sys.executable, ROOT / "tools/amalgamate.py", "--check"], check=True)
    with tempfile.TemporaryDirectory(prefix="sf3 stress ") as tmp:
        work = Path(tmp).resolve()
        driver = compile_test(work, "tests/stress/driver.c", args.cc, flags)
        worker = compile_test(work, "tests/stress/worker.c", args.cc)
        if args.suite in ("all", "diff"):
            differential(work, args.seed, args.rounds)
        if args.suite in ("all", "concurrent"):
            concurrent(work)
        if args.suite in ("all", "faults"):
            faults(work)


if __name__ == "__main__":
    main()
