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


def products(d):
    return {p.name: p.read_bytes() for p in (d / "out").iterdir()
            if p.is_file() and not p.name.startswith(".sf-tmp.")}


def state(d):
    return snapshot(d), (d / "db/history.sf3").read_bytes()


def settled(d):
    leftovers = [p for p in d.rglob("*") if ".sf-tmp." in p.name]
    assert not leftovers, leftovers


def launch(d, *, flavor="R", wide=True, mode="build", jobs=1, target="", cache=False,
           store=None, point="", nth=0, marker="", crash="", crash_nth=0):
    cmd = [driver, worker, flavor, str(int(wide)), mode, str(jobs), target, str(int(cache)),
           store.as_posix() if store else "", point, str(nth), marker, crash, str(crash_nth)]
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


def reusable(d, check_temps=True, **kwargs):
    before = state(d)
    report = build(d, **kwargs)
    assert report["result"] == 0 and not report["started"] and not report["commits"], report
    assert state(d) == before
    if check_temps:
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


CRASH_ORDER = ("write", "wrote", "close", "closed", "move", "moved", "accept", "commit")


def crash_cases(report):
    for name in CRASH_ORDER:
        counts = report["crash_calls"] if name in report["crash_calls"] else report["event_calls"]
        for nth in range(1, counts[name] + 1):
            yield name, nth


def reset_tree(template, target):
    if target.exists():
        shutil.rmtree(target)
    shutil.copytree(template, target)


def crash_sweep(base, template, label, prepare, build_opts, recover_opts):
    """Kill at every counted I/O operation and recover from each resulting state.

    A crash may leave .sf-tmp.* siblings because it bypasses all cleanup. The
    invariant is that they are ignored, the next normal build converges to the
    clean oracle, and the following build reuses every product.
    """
    probe = base / f"crash-{label}-probe"
    reset_tree(template, probe)
    prepare(probe)
    oracle = expected(probe)
    counts = build(probe, **build_opts)
    assert snapshot(probe) == oracle, (label, probe, snapshot(probe), oracle)
    assert counts["started"] > 0 or label == "cache-repair", (label, counts)
    case = base / f"crash-{label}-case"
    total = 0
    for point, nth in crash_cases(counts):
        reset_tree(template, case)
        prepare(case)
        child = launch(case, crash=point, crash_nth=nth, **build_opts)
        try:
            out, err = child.communicate(timeout=60)
        except sp.TimeoutExpired:
            child.kill()
            child.communicate()
            raise
        if child.returncode != 99:
            raise AssertionError((label, point, nth, child.returncode, out, err))
        try:
            build(case, **recover_opts)
            assert products(case) == expected(case), (label, point, nth)
            reusable(case, check_temps=False, **recover_opts)
        except Exception:
            print(f"Crash recovery: {label} {point} {nth}/{counts['crash_calls'].get(point, counts['event_calls'].get(point))}",
                  file=sys.stderr)
            raise
        total += 1
    print(f"Crash: {label} {total} kill points converge to a clean build and reuse OK", flush=True)


def crash(base):
    def edit(d):
        (d / "src/left").write_text("crash-left")
        (d / "src/right").write_text("crash-right")

    normal = workspace(base / "crash-normal-template")
    build(normal, cache=True)
    crash_sweep(base, normal, "build-cache", edit,
                {"cache": True, "jobs": 1}, {"cache": True, "jobs": 1})

    cold = workspace(base / "crash-cold-template")
    crash_sweep(base, cold, "cold", lambda d: None,
                {"jobs": 1}, {"jobs": 1})

    fast = workspace(base / "crash-fast-template")
    build(fast)
    crash_sweep(base, fast, "fast", edit,
                {"mode": "fast", "jobs": 1}, {"jobs": 1})

    verify = workspace(base / "crash-verify-template")
    build(verify)
    crash_sweep(base, verify, "verify", edit,
                {"mode": "verify", "jobs": 1}, {"jobs": 1})

    repair = workspace(base / "crash-repair-template")
    build(repair, cache=True)
    (repair / "out/final").unlink()
    crash_sweep(base, repair, "cache-repair", lambda d: None,
                {"cache": True, "jobs": 1}, {"cache": True, "jobs": 1})


def crash_rollback(base):
    """Cancel at ACCEPT, then die while the engine is restoring old outputs."""
    def edit(d):
        (d / "src/left").write_text("rollback-left")
        (d / "src/right").write_text("rollback-right")

    template = workspace(base / "crash-rollback-template")
    build(template)
    old = products(template)
    probe = base / "crash-rollback-probe"
    reset_tree(template, probe)
    edit(probe)
    report, err = result(launch(probe, mode="rollback", jobs=1), failure=True)
    assert not report["warnings"], (report, err)
    assert products(probe) == old, (report, err)
    counts = report["crash_calls"]
    case = base / "crash-rollback-case"
    total = 0
    for point in ("rollback-move", "rollback-moved"):
        for nth in range(1, counts[point] + 1):
            reset_tree(template, case)
            edit(case)
            child = launch(case, mode="rollback", jobs=1, crash=point, crash_nth=nth)
            try:
                out, err = child.communicate(timeout=60)
            except sp.TimeoutExpired:
                child.kill()
                child.communicate()
                raise
            if child.returncode != 99:
                raise AssertionError((point, nth, child.returncode, out, err))
            build(case, jobs=1)
            assert products(case) == expected(case), (point, nth)
            reusable(case, check_temps=False, jobs=1)
            total += 1
    assert total, report
    print(f"Crash: rollback {total} kill points converge to a clean build and reuse OK",
          flush=True)


def crash_shared(base):
    """Kill during local commit or shared publication; a fresh reader is the judge."""
    def edit(d):
        (d / "src/left").write_text("shared-left")
        (d / "src/right").write_text("shared-right")

    template = workspace(base / "crash-shared-template")
    build(template)
    probe = base / "crash-shared-probe"
    reset_tree(template, probe)
    edit(probe)
    probe_store = base / "crash-shared-store-probe"
    if probe_store.exists():
        shutil.rmtree(probe_store)
    counts = build(probe, mode="rebuild", jobs=1, store=probe_store)
    assert products(probe) == expected(probe)
    case = base / "crash-shared-case"
    reader = base / "crash-shared-reader"
    store = base / "crash-shared-store"
    total = 0
    for point, nth in crash_cases(counts):
        reset_tree(template, case)
        edit(case)
        if store.exists():
            shutil.rmtree(store)
        child = launch(case, mode="rebuild", jobs=1, store=store, crash=point, crash_nth=nth)
        try:
            out, err = child.communicate(timeout=60)
        except sp.TimeoutExpired:
            child.kill()
            child.communicate()
            raise
        if child.returncode != 99:
            raise AssertionError(("shared", point, nth, child.returncode, out, err))
        build(case, jobs=1)
        assert products(case) == expected(case), (point, nth)
        reusable(case, check_temps=False, jobs=1)
        reset_tree(template, reader)
        edit(reader)
        report = build(reader, jobs=1, store=store)
        assert products(reader) == expected(reader), (point, nth, report)
        assert not report["warnings"], (point, nth, report)
        reusable(reader, check_temps=False, jobs=1, store=store)
        total += 1
    print(f"Crash: shared-cache publication {total} kill points leave valid local and reader "
          "results OK", flush=True)


def recovery(base):
    def fresh(name):
        d = base / name
        if d.exists():
            shutil.rmtree(d)
        workspace(d)
        build(d, cache=True, jobs=1)
        assert products(d) == expected(d)
        return d

    # A crashed process releases its advisory lock automatically. A stale lock
    # file and unrelated .sf-tmp siblings must not block or enter the graph.
    d = fresh("recovery-stale")
    (d / "db/session.lock").write_bytes(b"stale lock contents\n")
    (d / "db/.sf-tmp.stale").write_bytes(b"partial history staging")
    (d / "out/.sf-tmp.stale").write_bytes(b"partial product staging")
    report = build(d, cache=True, jobs=1)
    assert report["reused"] == 4 and not report["started"] and not report["commits"], report
    assert products(d) == expected(d)
    (d / "src/left").write_text("after-stale")
    build(d, cache=True, jobs=1)
    assert products(d) == expected(d)
    reusable(d, check_temps=False, cache=True, jobs=1)
    print("Recovery: stale lock file and staging siblings are ignored OK", flush=True)

    # A missing history without an in-flight ownership record must not silently
    # adopt existing products. Every damaged history variant is also refused.
    d = fresh("recovery-missing-history")
    clean = products(d)
    (d / "db/history.sf3").unlink()
    report, err = result(launch(d, jobs=1), failure=True)
    assert "unowned output already exists" in err, (report, err)
    assert products(d) == clean
    for path in (d / "out").iterdir():
        if path.is_file():
            path.unlink()
    report = build(d, jobs=1)
    assert report["started"] == 4, report
    assert products(d) == clean
    reusable(d, cache=True, jobs=1)
    d = fresh("recovery-bad-history")
    path = d / "db/history.sf3"
    original = path.read_bytes()
    bad = [original[:1], original[:8], original[:len(original) // 2], original[:-1],
           original + b"tail", original[:-1] + bytes([original[-1] ^ 1])]
    for data in bad:
        path.write_bytes(data)
        before = state(d)
        report, err = result(launch(d, cache=True, jobs=1), failure=True)
        assert "invalid or damaged V3 history" in err, (report, err)
        assert state(d) == before, (report, err)
    path.write_bytes(original)
    reusable(d, cache=True, jobs=1)
    print("Recovery: existing products need ownership; damaged history is refused intact OK",
          flush=True)

    # The ownership journal itself is checksummed and never guesses: a damaged
    # or unknown record blocks the session before any product is touched.
    d = fresh("recovery-bad-claims")
    (d / "db/inflight.sf3").write_bytes(b"SF3I\x01\x00\x00\x00broken")
    before = state(d)
    report, err = result(launch(d, jobs=1), failure=True)
    assert "in-flight ownership journal" in err, (report, err)
    assert state(d) == before, (report, err)

    # A product interrupted at a rename may be absent while its backup and
    # staging siblings remain. Only published paths count as products.
    d = fresh("recovery-orphan-backup")
    clean = products(d)
    (d / "out/final").unlink()
    (d / "out/.sf-tmp.backup").write_bytes(clean["final"])
    build(d, jobs=1)
    assert products(d) == clean
    reusable(d, check_temps=False, jobs=1)

    # A truncated/corrupt local object must not be installed. Cache repair
    # falls back to execution and reaches the same product.
    d = fresh("recovery-bad-cache")
    clean = products(d)
    blobs = [p for p in (d / "db/objects").iterdir() if p.read_bytes() == clean["final"]]
    assert len(blobs) == 1, blobs
    blobs[0].write_bytes(clean["final"][:3])
    (d / "out/final").unlink()
    report = build(d, cache=True, jobs=1)
    assert products(d) == clean, report
    reusable(d, check_temps=False, cache=True, jobs=1)
    print("Recovery: orphan backup and corrupt local cache object are not trusted OK",
          flush=True)

    # Cleaning after an ordinary failed build still works. After an interrupted
    # first build, an uncommitted product must not be deleted by clean until a
    # normal build has claimed and committed it.
    d = fresh("recovery-clean-after-error")
    (d / "src/left").write_text("changed")
    report, err = result(launch(d, mode="rollback", jobs=1), failure=True)
    assert (d / "db/inflight.sf3").exists(), (report, err)
    report = build(d, mode="clean", jobs=1)
    assert report["result"] == 1, report
    assert not (d / "db/history.sf3").exists() and not (d / "out/final").exists()
    d = base / "recovery-cold-clean"
    if d.exists():
        shutil.rmtree(d)
    workspace(d)
    child = launch(d, jobs=1, crash="accept", crash_nth=1)
    out, err = child.communicate(timeout=60)
    assert child.returncode == 99, (child.returncode, out, err)
    assert (d / "db/inflight.sf3").exists()
    report, err = result(launch(d, mode="clean", jobs=1), failure=True)
    assert "interrupted products remain" in err, (report, err)
    report = build(d, jobs=1)
    assert products(d) == expected(d), report
    report = build(d, mode="clean", jobs=1)
    assert report["result"] == 1, report
    assert not (d / "out/final").exists() and not (d / "db/history.sf3").exists()
    assert not (d / "db/inflight.sf3").exists()
    print("Recovery: clean after failure works; interrupted cold products require a build OK",
          flush=True)

    # A partial target owns only the products it actually observed. A crash
    # must not let the journal authorize overwriting another task's unowned file.
    d = base / "recovery-partial-claims"
    if d.exists():
        shutil.rmtree(d)
    workspace(d)
    (d / "out").mkdir()
    (d / "out/right").write_text("user data")
    child = launch(d, jobs=1, target="out/q", crash="accept", crash_nth=1)
    out, err = child.communicate(timeout=60)
    assert child.returncode == 99, (child.returncode, out, err)
    report, err = result(launch(d, jobs=1, target="out/right"), failure=True)
    assert "unowned output already exists" in err, (report, err)
    assert (d / "out/right").read_text() == "user data"
    print("Recovery: partial-target journal does not claim unobserved outputs OK", flush=True)


def memory(base):
    def edit(d):
        (d / "src/left").write_text("memory-left")
        (d / "src/right").write_text("memory-right")

    def sweep(d, template, label, prepare, opts):
        reset_tree(template, d)
        prepare(d)
        count = build(d, **opts)["calls"]["alloc"]
        assert count > 0, (label, count)
        for nth in range(1, count + 1):
            reset_tree(template, d)
            prepare(d)
            child = launch(d, point="alloc", nth=nth, **opts)
            try:
                out, err = child.communicate(timeout=60)
            except sp.TimeoutExpired:
                child.kill()
                child.communicate()
                raise
            if child.returncode != 1 or out or "out of memory" not in err:
                raise AssertionError((label, nth, child.returncode, out, err))
            try:
                build(d, **opts)
                assert products(d) == expected(d), (label, nth)
                reusable(d, check_temps=False, **opts)
            except Exception:
                print(f"Memory recovery: {label} allocation {nth}/{count}", file=sys.stderr)
                raise
        print(f"Memory: {label} {count} allocation failures recover and reuse OK", flush=True)

    d = base / "memory-case"
    empty = workspace(base / "memory-empty-template")
    sweep(d, empty, "cold", lambda x: None, {"jobs": 1})

    warm_template = base / "memory-warm-template"
    reset_tree(empty, d)
    build(d, cache=True, jobs=1)
    reset_tree(d, warm_template)
    sweep(d, warm_template, "incremental-cache", edit, {"cache": True, "jobs": 1})


def main():
    global driver, worker
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cc", default=os.environ.get("CC", "gcc"))
    parser.add_argument("--sanitize", action="store_true", help="instrument the engine with ASan and UBSan")
    parser.add_argument("--suite", choices=("all", "base", "diff", "concurrent", "faults",
                                           "crash", "recovery", "memory"), default="all")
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
        if args.suite in ("all", "base", "diff"):
            differential(work, args.seed, args.rounds)
        if args.suite in ("all", "base", "concurrent"):
            concurrent(work)
        if args.suite in ("all", "base", "faults"):
            faults(work)
        if args.suite in ("all", "crash"):
            crash(work)
            crash_rollback(work)
            crash_shared(work)
        if args.suite in ("all", "recovery"):
            recovery(work)
        if args.suite in ("all", "memory"):
            memory(work)


if __name__ == "__main__":
    main()
