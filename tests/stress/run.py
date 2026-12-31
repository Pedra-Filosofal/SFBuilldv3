#!/usr/bin/env python3
"""Reproducible stateful tests of the real SFBuild scheduler in disposable workspaces."""
import argparse
import json
import os
from pathlib import Path
import random
import shutil
import signal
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


def kinds_workspace(d):
    workspace(d)
    (d / "src/seed").write_bytes(b"seed")
    return d


def kinds_products(d):
    root = d / "out/tree"
    tree = {}
    if root.is_dir():
        for p in sorted(root.rglob("*")):
            if p.is_file() and ".sf-tmp." not in p.name:
                tree[p.relative_to(root).as_posix()] = p.read_bytes()
    prog = d / "out/prog"
    join = d / "out/join"
    return {"tree": tree, "prog": prog.read_bytes() if prog.is_file() else None,
            "join": join.read_bytes() if join.is_file() else None}


def kinds_expected(d):
    seed = (d / "src/seed").read_bytes()
    data = b"tree" + seed
    return {"tree": {"a": data, "sub/b": data}, "prog": b"prog" + seed, "join": b"K"}


def conflict_workspace(d, hidden):
    workspace(d)
    (d / "src/seed").write_bytes(b"seed")
    (d / "hidden").write_bytes(hidden)
    return d


def state(d):
    return snapshot(d), (d / "db/history.sf3").read_bytes()


def settled(d):
    leftovers = [p for p in d.rglob("*") if ".sf-tmp." in p.name]
    assert not leftovers, leftovers


def launch(d, *, flavor="R", wide=True, mode="build", jobs=1, target="", cache=False,
           store=None, point="", nth=0, marker="", crash="", crash_nth=0, cancel_marker="",
           log=None, workload="", commit_gate="", start_go="", creationflags=0):
    cmd = [driver, worker, flavor, str(int(wide)), mode, str(jobs), target, str(int(cache)),
           store.as_posix() if store else "", point, str(nth), marker, crash, str(crash_nth),
           cancel_marker, workload, commit_gate, start_go]
    if log is not None:
        # A crash may leave children holding the test's standard handles. A
        # regular file avoids waiting for pipe EOF until those children exit.
        with open(log, "wb") as out:
            return sp.Popen(cmd, cwd=d, stdout=out, stderr=out, creationflags=creationflags)
    return sp.Popen(cmd, cwd=d, text=True, stdout=sp.PIPE, stderr=sp.PIPE,
                    creationflags=creationflags)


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
        assert (d / "db/inflight.sf3").exists(), (nth, q, err)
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
    assert not (d / "db/inflight.sf3").exists()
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


def every_crash_case(report):
    for name, count in report["crash_calls"].items():
        if name.startswith("rollback"):
            continue
        for nth in range(1, count + 1):
            yield name, nth
    for name, count in report["event_calls"].items():
        for nth in range(1, count + 1):
            yield name, nth


def crash_kinds(base):
    def edit(d):
        (d / "src/seed").write_bytes(b"kind-edit")

    for cache in (False, True):
        template = kinds_workspace(base / f"crash-kinds-template-{int(cache)}")
        built = build(template, workload="kinds", jobs=1, cache=cache)
        assert kinds_products(template) == kinds_expected(template), built
        probe = base / f"crash-kinds-probe-{int(cache)}"
        reset_tree(template, probe)
        edit(probe)
        counts = build(probe, workload="kinds", jobs=1, cache=cache)
        assert kinds_products(probe) == kinds_expected(probe), counts
        assert counts["started"] == 3, counts
        case = base / f"crash-kinds-case-{int(cache)}"
        total = 0
        for point, nth in crash_cases(counts):
            reset_tree(template, case)
            edit(case)
            child = launch(case, workload="kinds", jobs=1, cache=cache, crash=point,
                           crash_nth=nth)
            out, err = child.communicate(timeout=60)
            if child.returncode != 99:
                raise AssertionError(("kinds", cache, point, nth, child.returncode, out, err))
            report = build(case, workload="kinds", jobs=1, cache=cache)
            assert kinds_products(case) == kinds_expected(case), (cache, point, nth, report)
            again = build(case, workload="kinds", jobs=1, cache=cache)
            assert not again["started"] and again["reused"] == 3 and not again["commits"], (
                cache, point, nth, again)
            total += 1
        print(f"Crash: tree/program {'cache' if cache else 'cold'} {total} kill points converge "
              "and reuse OK", flush=True)


def crash_clean(base):
    def check(d, workload):
        if workload == "kinds":
            assert kinds_products(d) == kinds_expected(d), (d, kinds_products(d))
        else:
            assert products(d) == expected(d), (d, products(d), expected(d))

    def sweep(template, label, workload):
        case = base / f"crash-clean-{label}"
        probe = base / f"crash-clean-{label}-probe"
        reset_tree(template, probe)
        counts = build(probe, mode="clean", workload=workload, jobs=1)
        total = 0
        for point, nth in every_crash_case(counts):
            reset_tree(template, case)
            child = launch(case, mode="clean", workload=workload, jobs=1, crash=point,
                           crash_nth=nth)
            out, err = child.communicate(timeout=60)
            if child.returncode != 99:
                raise AssertionError((label, point, nth, child.returncode, out, err))
            report = build(case, workload=workload, jobs=1)
            check(case, workload)
            again = build(case, workload=workload, jobs=1)
            assert not again["started"] and not again["commits"], (label, point, nth, report, again)
            total += 1
        assert total, counts
        print(f"Crash: clean {label} {total} kill points recover and reuse OK", flush=True)

    template = workspace(base / "crash-clean-template")
    build(template, jobs=1)
    sweep(template, "files", "")
    kinds = kinds_workspace(base / "crash-clean-kinds-template")
    build(kinds, workload="kinds", jobs=1)
    sweep(kinds, "tree-program", "kinds")


def crash_tickets(base):
    names = ("ticket-abc123", "ticket-zzzz99", ".sf-tmp.ABC123")
    fixture = base / "ticket-fixture"
    if fixture.exists():
        shutil.rmtree(fixture)
    (fixture / "db/pending").mkdir(parents=True)
    for name in names:
        (fixture / "db/pending" / name).write_bytes(b"")
    result_dir = base / "ticket-probe"
    reset_tree(fixture, result_dir)
    child = launch(result_dir, workload="recover", jobs=1)
    out, err = child.communicate(timeout=60)
    assert child.returncode == 0 and out, (child.returncode, out, err)
    report = json.loads(out)
    assert report["confirmed"] == len(names), (report, err)
    assert not any(p.is_file() for p in (result_dir / "db/pending").iterdir())

    case = base / "ticket-case"
    total = 0
    for point in ("remove", "removed"):
        for nth in range(1, len(names) + 1):
            reset_tree(fixture, case)
            child = launch(case, workload="recover", jobs=1, crash=point, crash_nth=nth)
            out, err = child.communicate(timeout=60)
            assert child.returncode == 99, (point, nth, child.returncode, out, err)
            child = launch(case, workload="recover", jobs=1)
            out, err = child.communicate(timeout=60)
            assert child.returncode == 0 and out, (point, nth, child.returncode, out, err)
            report = json.loads(out)
            remaining = len(names) - (nth - 1 if point == "remove" else nth)
            assert report["confirmed"] == remaining, (point, nth, report)
            assert not any(p.is_file() for p in (case / "db/pending").iterdir())
            total += 1
    print(f"Crash: pending remote ticket recovery {total} kill points complete without losing "
          "the state lock OK", flush=True)


def shared_publication(base):
    def check_conflict(d, hidden):
        assert (d / "out/conflict").read_bytes() == hidden

    # Two writers of the same action: one publishes while the other is paused
    # after local commit but before shared publication. The paused writer must
    # keep the existing manifest, and a fresh reader must hit it.
    store = base / "shared-same-store"
    if store.exists():
        shutil.rmtree(store)
    first = conflict_workspace(base / "shared-same-first", b"same")
    second = conflict_workspace(base / "shared-same-second", b"same")
    paused = launch(first, workload="conflict", store=store, jobs=1, commit_gate="commit-ready")
    wait_for([first / "commit-ready"], [paused])
    publish = build(second, workload="conflict", store=store, jobs=1)
    check_conflict(second, b"same")
    assert publish["stores"] >= 1, publish
    (first / "commit-ready.go").touch()
    report, err = result(paused)
    check_conflict(first, b"same")
    assert report["started"] == 1 and not report["warnings"], (report, err)
    reader = conflict_workspace(base / "shared-same-reader", b"same")
    hit = build(reader, workload="conflict", mode="shared-ro", store=store, jobs=1)
    check_conflict(reader, b"same")
    assert not hit["started"] and hit["shared"] >= 1, hit
    print("Shared concurrency: paused publisher keeps an identical manifest and a reader hits OK",
          flush=True)

    # The same interleaving with different hidden results must quarantine the
    # key before a third workspace can select either result.
    store = base / "shared-conflict-store"
    if store.exists():
        shutil.rmtree(store)
    first = conflict_workspace(base / "shared-conflict-first", b"first")
    second = conflict_workspace(base / "shared-conflict-second", b"second")
    paused = launch(first, workload="conflict", store=store, jobs=1, commit_gate="commit-ready")
    wait_for([first / "commit-ready"], [paused])
    publish = build(second, workload="conflict", store=store, jobs=1)
    check_conflict(second, b"second")
    assert publish["stores"] >= 1, publish
    (first / "commit-ready.go").touch()
    report, err = result(paused)
    check_conflict(first, b"first")
    assert report["warnings"] >= 1, (report, err)
    conflicts = list((store / "sf3-v1/conflicts").glob("*"))
    assert conflicts, store
    third = conflict_workspace(base / "shared-conflict-third", b"third")
    miss = build(third, workload="conflict", mode="shared-ro", store=store, jobs=1)
    check_conflict(third, b"third")
    assert miss["started"] == 1 and miss["warnings"] >= 1 and miss["shared"] == 0, miss
    print("Shared concurrency: different result quarantines the key before a reader runs OK",
          flush=True)


def shared_corruption(base):
    def edit(d):
        (d / "src/left").write_text("corrupt-left")
        (d / "src/right").write_text("corrupt-right")

    template = workspace(base / "shared-corrupt-template")
    build(template, jobs=1)
    store = base / "shared-corrupt-store"
    if store.exists():
        shutil.rmtree(store)
    producer = base / "shared-corrupt-producer"
    reset_tree(template, producer)
    edit(producer)
    report = build(producer, mode="rebuild", store=store, jobs=1)
    assert products(producer) == expected(producer) and report["stores"], report
    files = []
    for sub in ("actions", "cas"):
        directory = store / "sf3-v1" / sub
        if directory.is_dir():
            files += sorted(p for p in directory.iterdir() if p.is_file())
    assert files
    total = 0
    for index, path in enumerate(files):
        variant = base / f"shared-corrupt-{index}"
        if variant.exists():
            shutil.rmtree(variant)
        shutil.copytree(store, variant)
        target = variant / path.relative_to(store)
        data = target.read_bytes()
        target.write_bytes(data[:len(data) // 2] if len(data) > 8 else b"bad")
        reader = base / f"shared-corrupt-reader-{index}"
        reset_tree(template, reader)
        edit(reader)
        rebuilt = build(reader, store=variant, jobs=1)
        assert products(reader) == expected(reader), (index, path.name, rebuilt)
        fresh = base / f"shared-corrupt-fresh-{index}"
        reset_tree(template, fresh)
        edit(fresh)
        hit = build(fresh, store=variant, mode="shared-ro", jobs=1)
        assert products(fresh) == expected(fresh), (index, path.name, hit)
        assert not hit["started"] and hit["shared"] >= 1, (index, path.name, hit)
        total += 1
    print(f"Shared corruption: {total} truncated manifests/blobs rebuilt and reused safely OK",
          flush=True)


def crash_recipe(base, cc):
    def quoted(text):
        return text.replace("\\", "\\\\").replace('"', '\\"')

    def source(cl):
        driver = "SF_DRIVER_GNU"
        if cc == "cl":
            driver = "SF_DRIVER_MSVC"
        elif cc == "clang-cl":
            driver = "SF_DRIVER_CLANG_CL"
        flags = ["/D_CRT_SECURE_NO_WARNINGS", "/I.", f"/I{ROOT / 'tests/stress'}"]
        if not cl:
            flags = ["-I", ".", "-I", str(ROOT / "tests/stress")]
        flags_text = ", ".join('"' + quoted(str(flag)) + '"' for flag in flags)
        return "\n".join([
            "#define SF_BUILD_CLI",
            '#include "faults.h"',
            "#include <stdlib.h>",
            "#include <string.h>",
            "static void test_select_crash(void) {",
            '    const char *name = getenv("SF3_STRESS_CRASH");',
            "    if (!name || !*name) return;",
            "    for (size_t i = 0; i < CRASH_POINT_COUNT; i++)",
            "        if (!strcmp(name, crash_names[i])) crash_selected = (enum CrashPoint)i;",
            '    const char *nth = getenv("SF3_STRESS_CRASH_NTH");',
            "    crash_nth = nth ? (size_t)strtoull(nth, NULL, 10) : 0;",
            "}",
            "int main(int argc, char **argv) {",
            "    test_select_crash();",
            '    SF_Test tests[] = {{"smoke", SF_ARGS("{app}")}};',
            "    SF_Project project = {",
            '        .state = "db",',
            f'        .toolchain.driver = {driver},',
            '        .recipe = {.source = "build.c", .compiler = "' + cc + '",',
            f"                   .driver = {driver}, .flags = SF_ARGS({flags_text})}},",
            "        SF_TESTS(tests)",
            "    };",
            "    return sf_project_main(argc, argv, project);",
            "}",
            "",
        ])

    def compile_image(work, cl):
        exe = work / ("build.exe" if os.name == "nt" else "build")
        if cl:
            command = [cc, "/nologo", "/std:c11", "/utf-8", "/D_CRT_SECURE_NO_WARNINGS",
                       "/I.", f"/I{ROOT / 'tests/stress'}", "build.c", f"/Fe{exe.name}"]
        else:
            command = [cc, "-std=c11", "-Wall", "-Wextra", "-Werror", "-I.", "-I",
                       str(ROOT / "tests/stress"), "build.c", "-o", exe.name]
        sp.run(command, cwd=work, check=True, timeout=120)
        old = time.time() - 10
        os.utime(exe, (old, old))
        now = time.time()
        os.utime(work / "build.c", (now, now))
        return exe

    def run(case, crash="", nth=0):
        env = dict(os.environ)
        if crash:
            env["SF3_STRESS_CRASH"] = crash
            env["SF3_STRESS_CRASH_NTH"] = str(nth)
        else:
            env.pop("SF3_STRESS_CRASH", None)
            env.pop("SF3_STRESS_CRASH_NTH", None)
        return sp.run([str(case / ("build.exe" if os.name == "nt" else "build")), "test", "--list"],
                      cwd=case, env=env, capture_output=True, text=True, timeout=120)

    cl = cc in ("cl", "clang-cl")
    template = base / "recipe-template"
    template.mkdir()
    shutil.copy(ROOT / "dist/sf_build_v3.h", template / "sf_build_v3.h")
    (template / "build.c").write_text(source(cl), encoding="ascii")
    compile_image(template, cl)
    case = base / "recipe-case"
    total = 0
    for point in ("spawned", "wait", "move", "moved"):
        nth = 1
        while nth <= 16:
            reset_tree(template, case)
            child = run(case, point, nth)
            if child.returncode != 99:
                assert child.returncode == 0, (point, nth, child.returncode, child.stdout,
                                               child.stderr)
                break
            total += 1
            try:
                recovered = run(case)
                assert recovered.returncode == 0, (point, nth, recovered.stdout, recovered.stderr)
                settled = run(case)
                assert settled.returncode == 0 and "RECIPE" not in settled.stderr, (
                    point, nth, settled.stdout, settled.stderr)
            except Exception:
                print(f"Recipe recovery: {point} {nth}", file=sys.stderr)
                raise
            nth += 1
        else:
            raise AssertionError(("recipe crash count grew unexpectedly", point))
    assert total, "recipe refresh did not hit any crash point"
    print(f"Crash: recipe self-refresh {total} kill points leave a usable driver OK", flush=True)


def network_cache(base):
    root = os.environ.get("SF3_NETWORK_CACHE")
    if not root:
        print("Network cache: skipped (set SF3_NETWORK_CACHE to an SMB/NFS directory)",
              flush=True)
        return
    root_path = Path(root).resolve()
    assert root_path.is_dir(), root_path
    store = root_path / f"sf3-network-{os.getpid()}-{int(time.time() * 1000)}"
    store.mkdir()

    def edit(d):
        (d / "src/left").write_text("network-left")
        (d / "src/right").write_text("network-right")

    try:
        template = workspace(base / "network-template")
        build(template, jobs=1)
        producer = base / "network-producer"
        reset_tree(template, producer)
        edit(producer)
        report = build(producer, mode="rebuild", store=store, jobs=2)
        assert products(producer) == expected(producer) and report["stores"], report
        reader = base / "network-reader"
        reset_tree(template, reader)
        edit(reader)
        report = build(reader, store=store, mode="shared-ro", jobs=2)
        assert products(reader) == expected(reader), report
        assert not report["started"] and report["shared"] >= 1, report

        # Two publishers, one paused after local commit, exercise the lock
        # stripe and atomic manifest replacement on the supplied filesystem.
        conflict = store / "conflict"
        conflict.mkdir()
        first = conflict_workspace(base / "network-first", b"same")
        second = conflict_workspace(base / "network-second", b"same")
        paused = launch(first, workload="conflict", store=conflict, jobs=2,
                        commit_gate="commit-ready")
        wait_for([first / "commit-ready"], [paused])
        publish = build(second, workload="conflict", store=conflict, jobs=2)
        assert publish["stores"] >= 1 and (second / "out/conflict").read_bytes() == b"same"
        (first / "commit-ready.go").touch()
        report, err = result(paused)
        assert report["started"] == 1 and not report["warnings"], (report, err)
        assert (first / "out/conflict").read_bytes() == b"same"
        hit = conflict_workspace(base / "network-hit", b"same")
        report = build(hit, workload="conflict", store=conflict, mode="shared-ro", jobs=2)
        assert not report["started"] and report["shared"] >= 1, report
        assert (hit / "out/conflict").read_bytes() == b"same"

        # Truncate a manifest on the network cache. The next normal reader
        # repairs it; the following read-only reader must hit the repaired one.
        actions = sorted(p for p in (store / "sf3-v1/actions").iterdir() if p.is_file())
        assert actions
        data = actions[0].read_bytes()
        actions[0].write_bytes(data[:len(data) // 2])
        repair = base / "network-repair"
        reset_tree(template, repair)
        edit(repair)
        report = build(repair, store=store, jobs=2)
        assert products(repair) == expected(repair), report
        fresh = base / "network-fresh"
        reset_tree(template, fresh)
        edit(fresh)
        report = build(fresh, store=store, mode="shared-ro", jobs=2)
        assert products(fresh) == expected(fresh), report
        assert not report["started"] and report["shared"] >= 1, report
        print("Network cache: lock, atomic manifest replacement, repair and fresh reads OK",
              flush=True)
    finally:
        try:
            shutil.rmtree(store)
        except OSError as error:
            print(f"Network cache: cleanup left {store}: {error}", flush=True)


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
    assert not (d / "db/inflight.sf3").exists(), (report, err)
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

    # An ordinary failed cold build owns no installed products, so clean must
    # work afterwards. A failure when adding a new target preserves only the
    # commands that were already accepted in history.
    d = base / "recovery-ordinary-cold-failure"
    if d.exists():
        shutil.rmtree(d)
    workspace(d)
    (d / "fail-worker").touch()
    report, err = result(launch(d, jobs=1), failure=True)
    assert report["failed"] == 1 and not (d / "db/inflight.sf3").exists(), (report, err)
    report = build(d, mode="clean", jobs=1)
    assert report["result"] != -1 and not (d / "db/history.sf3").exists(), report
    (d / "fail-worker").unlink()
    report = build(d, jobs=1)
    assert products(d) == expected(d), report
    reusable(d, check_temps=False, jobs=1)
    print("Recovery: ordinary cold failure clears its claims and clean works OK", flush=True)

    d = fresh("recovery-ordinary-new-target")
    (d / "fail-worker").touch()
    report, err = result(launch(d, workload="extend", jobs=1), failure=True)
    assert report["failed"] == 1 and not (d / "db/inflight.sf3").exists(), (report, err)
    report = build(d, mode="clean", jobs=1)
    assert report["result"] == 1, report
    assert not (d / "db/history.sf3").exists()
    assert not (d / "out/join").exists() and not (d / "out/extra").exists()
    (d / "fail-worker").unlink()
    report = build(d, jobs=1)
    assert products(d) == expected(d), report
    reusable(d, check_temps=False, jobs=1)
    print("Recovery: ordinary failure while adding a target clears only session claims OK",
          flush=True)

    # A successful build for one target must not erase claims for products
    # installed by an earlier crash of a different partial target.
    d = base / "recovery-partial-claims-preserved"
    if d.exists():
        shutil.rmtree(d)
    workspace(d)
    child = launch(d, jobs=1, target="out/q", crash="accept", crash_nth=1)
    out, err = child.communicate(timeout=60)
    assert child.returncode == 99, (child.returncode, out, err)
    claims = d / "db/inflight.sf3"
    assert claims.exists() and b"out/p" in claims.read_bytes() and b"out/q" in claims.read_bytes()
    report = build(d, target="out/right", jobs=1)
    assert report["result"] == 1, report
    data = claims.read_bytes()
    assert b"out/p" in data and b"out/q" in data and b"out/right" not in data
    report = build(d, jobs=1)
    assert products(d) == expected(d), report
    assert not claims.exists()
    reusable(d, check_temps=False, jobs=1)
    print("Recovery: partial-success build preserves earlier crash claims and later converges OK",
          flush=True)


def lifecycle(base):
    def release_files(d):
        try:
            (d / "release").touch()
        except OSError:
            pass

    # Kill the engine immediately after creating a worker that has a child of
    # its own. Both remain alive until we release the gate. A new build must
    # get the state lock and converge; the late staging write must not publish.
    d = workspace(base / "life-spawn-nested")
    (d / "gate").touch()
    log = base / "life-spawn-nested.log"
    child = launch(d, flavor="Lchild", target="out/right", jobs=1, crash="spawned",
                   crash_nth=1, log=log)
    try:
        child.communicate(timeout=60)
        assert child.returncode == 99, (child.returncode, log.read_text(errors="replace"))
        wait_for([d / "ready-Lchild", d / "ready-leaf"], [])
        assert not (d / "finished-leaf").exists()
        assert not (d / "finished-Lchild").exists()
        (d / "gate").unlink()
        report = build(d, jobs=1, flavor="R")
        assert products(d) == expected(d, flavor="R"), report
        reusable(d, check_temps=False, jobs=1, flavor="R")
        (d / "release").touch()
        wait_for([d / "finished-leaf", d / "finished-Lchild"], [])
        assert products(d) == expected(d, flavor="R")
        reusable(d, check_temps=False, jobs=1, flavor="R")
    finally:
        release_files(d)
    print("Lifecycle: spawn crash with live child/grandchild releases lock, ignores late write "
          "and recovers OK", flush=True)

    # Kill while the engine is blocked waiting for a live worker.
    d = workspace(base / "life-wait")
    (d / "gate").touch()
    log = base / "life-wait.log"
    child = launch(d, flavor="L", target="out/right", jobs=1, crash="wait", crash_nth=1, log=log)
    try:
        child.communicate(timeout=60)
        assert child.returncode == 99, (child.returncode, log.read_text(errors="replace"))
        wait_for([d / "ready-L"], [])
        (d / "gate").unlink()
        report = build(d, jobs=1, flavor="R")
        assert products(d) == expected(d, flavor="R"), report
        reusable(d, check_temps=False, jobs=1, flavor="R")
        (d / "release").touch()
        wait_for([d / "finished-L"], [])
        assert products(d) == expected(d, flavor="R")
        reusable(d, check_temps=False, jobs=1, flavor="R")
    finally:
        release_files(d)
    print("Lifecycle: wait crash with live worker recovers before the late staging write OK",
          flush=True)

    # Cancellation while the child is alive is observed at the next barrier;
    # the child finishes, the build does not commit and the tree converges.
    d = workspace(base / "life-cancel")
    (d / "gate").touch()
    child = launch(d, flavor="L", target="out/right", jobs=1, cancel_marker="cancel-now")
    try:
        wait_for([d / "ready-L"], [child])
        (d / "cancel-now").touch()
        # Cancellation is cooperative while the scheduler waits for a live
        # child: no result is invented and the process stays blocked.
        time.sleep(0.25)
        assert child.poll() is None and not (d / "finished-L").exists()
        started = time.monotonic()
        (d / "release").touch()
        report, err = result(child, failure=True)
        assert time.monotonic() - started < 10
        assert report["started"] == 1 and not report["commits"], (report, err)
        wait_for([d / "finished-L"], [])
        (d / "gate").unlink()
        report = build(d, jobs=1, flavor="R")
        assert products(d) == expected(d, flavor="R"), report
        reusable(d, check_temps=False, jobs=1, flavor="R")
    finally:
        release_files(d)
    print("Lifecycle: cancellation with a live child ends without commit and recovers OK",
          flush=True)

    # CTRL_BREAK is the programmatically reachable Windows console event.
    # Driver and worker share a new process group and receive it by default.
    if os.name == "nt":
        d = workspace(base / "life-ctrl-break")
        (d / "gate").touch()
        log = base / "life-ctrl-break.log"
        flags = getattr(sp, "CREATE_NEW_PROCESS_GROUP", 0)
        child = launch(d, flavor="L", target="out/right", jobs=1, log=log,
                       creationflags=flags)
        sent = False
        try:
            wait_for([d / "ready-L"], [child])
            try:
                os.kill(child.pid, signal.CTRL_BREAK_EVENT)
                sent = True
            except OSError as error:
                print(f"Lifecycle: CTRL_BREAK skipped ({error})", flush=True)
            if sent:
                child.wait(timeout=30)
                assert child.returncode not in (0, 99), (
                    child.returncode, log.read_text(errors="replace"))
                (d / "gate").unlink()
                report = build(d, jobs=1, flavor="R")
                assert products(d) == expected(d, flavor="R"), report
                reusable(d, check_temps=False, jobs=1, flavor="R")
                print("Lifecycle: CTRL_BREAK terminates with the live worker and recovers OK",
                      flush=True)
            else:
                (d / "gate").unlink()
                (d / "release").touch()
                child.wait(timeout=60)
        finally:
            release_files(d)

    # POSIX signal termination while a worker is waiting: recovery and late
    # write safety must match an abrupt process kill.
    if os.name != "nt":
        for sig in (signal.SIGTERM, signal.SIGINT):
            d = workspace(base / f"life-signal-{sig.name.lower()}")
            (d / "gate").touch()
            log = base / f"life-signal-{sig.name.lower()}.log"
            child = launch(d, flavor="L", target="out/right", jobs=1, log=log)
            try:
                wait_for([d / "ready-L"], [child])
                child.send_signal(sig)
                child.communicate(timeout=30)
                assert child.returncode == -sig.value, (
                    sig.name, child.returncode, log.read_text(errors="replace"))
                (d / "gate").unlink()
                report = build(d, jobs=1, flavor="R")
                assert products(d) == expected(d, flavor="R"), report
                reusable(d, check_temps=False, jobs=1, flavor="R")
                (d / "release").touch()
                wait_for([d / "finished-L"], [])
                assert products(d) == expected(d, flavor="R")
                reusable(d, check_temps=False, jobs=1, flavor="R")
            finally:
                release_files(d)
        print("Lifecycle: SIGTERM/SIGINT with a live worker leave a recoverable state OK",
              flush=True)
    else:
        print("Lifecycle: POSIX signal cases skipped on Windows", flush=True)


def memory(base):
    def edit(d):
        (d / "src/left").write_text("memory-left")
        (d / "src/right").write_text("memory-right")

    def sweep(d, template, label, prepare, opts, recover=None, stores=None, after=None,
              check=None, limit=None):
        recover = dict(opts if recover is None else recover)
        opts = dict(opts)
        probe_opts = dict(opts)
        if stores is not None:
            probe_opts["store"] = stores / "probe"
            if probe_opts["store"].exists():
                shutil.rmtree(probe_opts["store"])
        reset_tree(template, d)
        prepare(d)
        count = build(d, **probe_opts)["calls"]["alloc"]
        assert count > 0, (label, count)
        if check:
            check(d)
        else:
            assert products(d) == expected(d), label
        if limit and count > limit:
            positions = {0, count - 1} | {round(i * (count - 1) / (limit - 1))
                                         for i in range(limit)}
            points = [position + 1 for position in sorted(positions)]
        else:
            points = list(range(1, count + 1))
        for nth in points:
            reset_tree(template, d)
            prepare(d)
            run_opts = dict(opts)
            store = None
            if stores is not None:
                store = stores / str(nth)
                if store.exists():
                    shutil.rmtree(store)
                run_opts["store"] = store
            child = launch(d, point="alloc", nth=nth, **run_opts)
            try:
                out, err = child.communicate(timeout=60)
            except sp.TimeoutExpired:
                child.kill()
                child.communicate()
                raise
            if child.returncode != 1 or out or "out of memory" not in err:
                raise AssertionError((label, nth, child.returncode, out, err))
            try:
                build(d, **recover)
                if check:
                    check(d)
                else:
                    assert products(d) == expected(d), (label, nth)
                reusable(d, check_temps=False, **recover)
                if after:
                    after(d, store)
            except Exception:
                print(f"Memory recovery: {label} allocation {nth}/{count}", file=sys.stderr)
                raise
            if store is not None and store.exists():
                shutil.rmtree(store)
        if len(points) == count:
            print(f"Memory: {label} {count} allocation failures recover and reuse OK", flush=True)
        else:
            print(f"Memory: {label} {len(points)}/{count} deterministic allocation failures "
                  "recover and reuse OK", flush=True)

    d = base / "memory-case"
    empty = workspace(base / "memory-empty-template")
    sweep(d, empty, "cold", lambda x: None, {"jobs": 1})

    warm_template = base / "memory-warm-template"
    reset_tree(empty, d)
    build(d, cache=True, jobs=1)
    reset_tree(d, warm_template)
    sweep(d, warm_template, "incremental-cache", edit, {"cache": True, "jobs": 1})

    reset_tree(warm_template, d)
    edit(d)
    sweep(d, warm_template, "verify", edit, {"mode": "verify", "jobs": 1}, {"jobs": 1}, limit=17)

    sweep(d, warm_template, "fast", edit, {"mode": "fast", "jobs": 1}, {"jobs": 1}, limit=17)

    reset_tree(warm_template, d)
    (d / "out/final").unlink()
    repair_template = base / "memory-repair-template"
    reset_tree(d, repair_template)
    sweep(d, repair_template, "cache-repair", lambda x: None,
          {"cache": True, "jobs": 1}, {"cache": True, "jobs": 1}, limit=17)

    stores = base / "memory-stores"

    def reader(done, store):
        reader_dir = base / "memory-shared-reader"
        reset_tree(warm_template, reader_dir)
        edit(reader_dir)
        report = build(reader_dir, jobs=1, store=store)
        assert products(reader_dir) == expected(reader_dir), report
        reusable(reader_dir, check_temps=False, jobs=1, store=store)

    sweep(d, warm_template, "shared-cache", edit, {"mode": "rebuild", "jobs": 1},
          {"jobs": 1}, stores, reader, limit=17)

    kind_template = kinds_workspace(base / "memory-kinds-template")
    build(kind_template, workload="kinds", jobs=1)

    def kind_edit(x):
        (x / "src/seed").write_bytes(b"kind-memory")

    def kind_check(x):
        assert kinds_products(x) == kinds_expected(x), (x, kinds_products(x))

    sweep(d, kind_template, "tree-program", kind_edit, {"workload": "kinds", "jobs": 1},
          {"workload": "kinds", "jobs": 1}, check=kind_check, limit=17)


def main():
    global driver, worker
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cc", default=os.environ.get("CC", "gcc"))
    parser.add_argument("--sanitize", action="store_true", help="instrument the engine with ASan and UBSan")
    parser.add_argument("--suite", choices=("all", "base", "diff", "concurrent", "faults",
                                           "crash", "recovery", "lifecycle", "memory", "extras",
                                           "shared", "tickets", "recipe", "network"),
                        default="all")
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
            crash_kinds(work)
            crash_clean(work)
            crash_tickets(work)
            shared_publication(work)
            shared_corruption(work)
            crash_recipe(work, args.cc)
        if args.suite in ("all", "recovery"):
            recovery(work)
        if args.suite in ("all", "lifecycle"):
            lifecycle(work)
        if args.suite == "extras":
            crash_kinds(work)
            crash_clean(work)
            crash_tickets(work)
            shared_publication(work)
            shared_corruption(work)
        if args.suite == "shared":
            shared_publication(work)
            shared_corruption(work)
        if args.suite == "tickets":
            crash_tickets(work)
        if args.suite == "recipe":
            crash_recipe(work, args.cc)
        if args.suite == "network":
            network_cache(work)
        if args.suite in ("all", "memory"):
            memory(work)


if __name__ == "__main__":
    main()
