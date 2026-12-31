"""Linux/POSIX qualification in isolated workspaces. Requires Python 3.9+, gcc and ar."""
import argparse
import hashlib
import json
import os
from pathlib import Path
import random
import shlex
import shutil
import subprocess as sp
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[1]
parser = argparse.ArgumentParser()
parser.add_argument("--scale", action="store_true")
parser.add_argument("--sanitize", action="store_true")
parser.add_argument("--rounds", type=int, default=32)
args = parser.parse_args()
if not __debug__:
    sys.exit("Run without python -O. The tests use assertions.")
cc = shlex.split(os.getenv("CC", "gcc"))
flags = ["-Wall", "-Wextra", "-Werror", "-std=c11", "-O1", "-g", "-I", str(ROOT / "dist")]
if args.sanitize:
    flags += ["-fsanitize=address,undefined", "-fno-omit-frame-pointer", "-fno-pie", "-no-pie"]
    os.environ.setdefault("UBSAN_OPTIONS", "halt_on_error=1")


def run(argv, cwd, code=0, env=None):
    proc = sp.run(argv, cwd=cwd, text=True, capture_output=True, timeout=180, env=env)
    assert proc.returncode == code, (proc.returncode, argv, proc.stdout, proc.stderr)
    return proc


def workspace(base, name):
    d = base / name
    (d / "src").mkdir(parents=True)
    return d


def build(d, *cmd, code=0, **changes):
    env = {**os.environ, "CC": "gcc", **changes}
    return run([d.parent / "driver", *cmd], d, code, env)


def stats(d, *cmd, code=0, **changes):
    info = build(d, "--json", "--stats", *cmd, code=code, **changes)
    events = [json.loads(line) for line in info.stderr.splitlines() if line.startswith('{"schema":3,')]
    assert events[-1]["event"] == "stats"
    return events[-1]


def result(d, name="app"):
    return sp.run([d / name], cwd=d, capture_output=True, timeout=4).returncode


def fast_mode(base):
    d = workspace(base, "fast-cli")
    (d / "src/main.c").write_text('#include "value.h"\nint main(void){return VALUE;}\n')
    header = d / "src/value.h"
    header.write_text("#define VALUE 0\n")
    assert "--fast" in build(d, "--help").stdout
    for cmd in ("verify", "certify", "check-certificate", "--cache", "--shared-cache=store", "clean"):
        error = json.loads(build(d, cmd, "--fast", "--json", code=2).stderr)
        assert error["event"] == "error" and "--fast" in error["detail"]
    assert not (d / ".sf-v3").exists()
    events = [json.loads(row) for row in build(d, "--fast", "--json").stderr.splitlines()]
    assert not any(e["event"] == "accept" for e in events)
    assert events[-1]["event"] == "commit" and events[-1]["detail"] == "provisional"
    out = build(d, "run", "--fast").stderr
    assert "[fast] Up to date" in out and "2 reused, 0 executed" in out
    again = stats(d, "plan", "--fast")
    assert again["fast"] and again["reused"] == 2 and not again["pending"]
    assert "Needs validation after --fast" in build(d, "why").stderr
    assert "provisional output from --fast" in build(d, "why", "-v").stderr
    for options in ([], ["--fast"]):
        rows = [json.loads(line) for line in build(d, "provenance", *options).stdout.splitlines()]
        assert len(rows) == 2 and all(p["provisional"] for p in rows)
        assert all(p["predicted_current"] == bool(options) for p in rows)
    assert stats(d, "plan")["pending"] == 2
    build(d, "certify", "--", "proof.sf3c", code=3)
    assert not (d / "proof.sf3c").exists()
    header.write_text("#define VALUE 42\n")
    assert stats(d, "--fast")["started"] == 2
    build(d, "--fast", "run", code=42)
    normal = stats(d, "--cache")
    assert not normal["fast"] and normal["started"] == 2 and not normal["restored"]
    build(d, "certify", "--", "proof.sf3c")
    assert stats(d, "--fast")["reused"] == 2
    assert stats(d, "--fast", "rebuild")["started"] == 2
    idle = build(d, "watch", "--fast", "--rounds=3", "--interval-ms=1").stderr
    assert idle.splitlines() == ["[sf3] Watching src every 1 ms [fast]"]
    assert stats(d, "verify")["started"] == 4
    assert stats(d)["reused"] == 2


def cli_feedback(base):
    d = workspace(base, "feedback")
    main = d / "src/main.c"
    main.write_text("int main(int argc, char **argv){(void)argv;return argc-1;}\n")
    assert "--jobs N" in build(d, "--help").stdout
    for args, expected in [
        (["--jobs"], "missing value"),
        (["--jobs", "0"], "1..1000000"),
        (["-j", "-2"], "1..1000000"),
        (["--jobs=1000001"], "1..1000000"),
        (["--driver=unknown"], "gnu, msvc or clang-cl"),
        (["--rounds=0"], "--rounds"),
        (["--interval-ms=-2"], "--interval-ms"),
        (["--interval-ms=50"], "watch"),
        (["--bad=private"], "unknown option"),
        (["buid"], "unknown command"),
        (["run", "not-the-app"], "after --"),
        (["--list"], "requires test"),
        (["--jbos=private"], "Try '--jobs'"),
        (["--cache-read-only"], "--shared-cache"),
        (["--shared-cache=relative"], "absolute"),
        (["--confirm-stopped=ticket"], "recover"),
        (["recover", "--stats"], "--stats"),
        (["distributed"], "--worker"),
        (["--worker=local,1"], "--executor-id"),
        (["--worker=local,0", "--executor-id=dev"], "slots"),
        (["--worker=local", "--executor-id=dev"], "HOST,SLOTS"),
        (["--show-argv"], "provenance"),
        (["certify"], "exactly one path"),
        (["impact"], "one nonempty path"),
        (["clean", "--", "app"], "does not accept targets"),
        (["--profile=fast"], "--profile"),
        (["--driver=msvc", "--profile=sanitize"], "requires --driver=gnu"),
    ]:
        err = build(d, *args, code=2)
        assert not err.stdout and expected in err.stderr and "private" not in err.stderr, err
    err = json.loads(build(d, "--driver=bad", "--json", code=2).stderr)
    assert err["event"] == "error" and err["code"] == 2 and "--driver" in err["detail"]
    assert not (d / ".sf-v3").exists()
    first = build(d, "--jobs", "2", "--cache")
    assert not first.stdout and "[1/2] CC   src/main.c" in first.stderr and "[2/2] LINK app" in first.stderr
    assert first.stderr.endswith("0 reused, 2 executed, 0 failed\n")
    for opts in (["--jobs=2"], ["-j2"], ["-j", "2"]):
        out = build(d, *opts).stderr
        assert out.startswith("[sf3] Up to date in ") and out.endswith(" ms | 2 reused, 0 executed, 0 failed\n")
    assert not build(d, "-q").stderr
    detailed = build(d, "--stats").stderr
    assert "started" in detailed and "executed" not in detailed
    events = [json.loads(line) for line in build(d, "rebuild", "--json", "-v", "--stats").stderr.splitlines()]
    commands = [e["argv"] for e in events if e["event"] == "command"]
    assert len(commands) == 2 and "{out}" not in str(commands) and "{dep}" not in str(commands)
    assert events[-1]["elapsed_ms"] >= 0
    obj, app = map(json.loads, build(d, "targets").stdout.splitlines())
    plan = build(d, "plan", "--", obj)
    assert "[1/1] plan" in plan.stderr and "executed" not in plan.stderr
    assert not build(d, "graph").stderr
    assert not build(d, "provenance").stderr
    assert not build(d, "run", "-q", "--", "--jobs", "0", code=2).stderr
    (d / app).unlink()
    repair = build(d, "--cache").stderr
    assert "[2/2] restore" in repair and "1 reused, 0 executed, 1 restored, 0 failed" in repair
    for cmd in (["verify"], ["watch", "--rounds=2", "--interval-ms=1"]):
        events = [json.loads(row) for row in build(d, *cmd, "--json").stderr.splitlines()]
        assert all(e["total"] == 2 for e in events)
        assert [e["current"] for e in events if "current" in e] == [1, 2, 1, 2]
    main.write_text("#error invalid\n")
    assert build(d, code=1).stderr.endswith("1 failed\n")
    print("CLI: usage, jobs, task progress, quiet, stats, restoration and failures OK")


def regression(base):
    cold = workspace(base, "cold-verify")
    (cold / "src/main.c").write_text("int main(void){return 0;}\n")
    first = stats(cold, "verify")
    assert first["started"] == 4 and first["commits"] == 1
    assert stats(cold)["reused"] == 2
    d = workspace(base, "cli")
    m = d / "src/main.c"
    a, b = (d / "src/a.h"), (d / "src/b.h")
    a.write_text("#define A 2\n")
    b.write_text("#define B 3\n")
    body = "int main(void){return A+B;}\n"
    m.write_text('#include "a.h"\n#include "b.h"\n' + body)
    assert stats(d, "plan")["pending"] == 2 and not (d / ".sf-v3").exists()
    assert stats(d, "--cache")["started"] == 2 and result(d) == 5
    assert stats(d, "--cache", UNUSED="changed")["reused"] == 2
    graph = build(d, "impact", "--", "src/a.h").stdout.splitlines()
    assert len(graph) == 2 and all(json.loads(line)["event"] == "affected" for line in graph)
    assert len(build(d, "consumers", "--", "src/a.h").stdout.splitlines()) == 1
    assert json.loads(build(d, "compdb").stdout)[0]["arguments"][-2] == "-o"
    m.write_text('#include "b.h"\n#include "a.h"\n' + body)
    assert stats(d, "--cache")["started"] == 1
    for _ in range(3):
        assert stats(d, "--cache")["reused"] == 2
    state = d / ".sf-v3/app/history.sf3"
    previous = state.read_bytes()
    assert stats(d, "verify")["started"] == 4
    assert state.read_bytes() == previous, "serialization changed for equivalent evidence"
    app = (d / "app").read_bytes()
    m.write_text("int missing(void); int main(void){return missing();}\n")
    assert stats(d, code=1)["commits"] == 0
    assert state.read_bytes() == previous and (d / "app").read_bytes() == app
    m.write_text('#include "b.h"\n#include "a.h"\n' + body)
    assert stats(d)["started"] == 0, "rollback did not restore old object"
    state.write_bytes(previous[:-1])
    build(d, "clean", code=1)
    assert (d / "app").read_bytes() == app
    state.write_bytes(previous)
    build(d, "run", code=5)
    build(d, "--profile=debug")
    build(d, "--profile=release")
    build(d, "clean", "--profile=release")
    assert (d / "app.debug").exists() and not (d / "app.release").exists()
    assert stats(d, "watch", "--rounds=2", "--interval-ms=1")["reused"] == 2
    build(d, "clean")
    assert not (d / "app").exists() and (d / "app.debug").exists()
    (d / "app").write_text("not owned")
    build(d, code=1)
    assert (d / "app").read_text() == "not owned"
    print("CLI: order, queries, reproducibility, rollback, ownership, state integrity and profiles OK")


def wrappers(base):
    d = workspace(base, "wrappers")
    m = d / "src/main.c"
    m.write_text("int main(void){return VALUE;}\n")
    ccfile = d / "wrapper"
    ccfile.write_text('#!/bin/sh\ncase "$0" in *aliascc) v=7;; *) v=1;; esac\nexec gcc -DVALUE=$v "$@"\n')
    ccfile.chmod(0o755)
    (d / "aliascc").symlink_to(ccfile.name)
    build(d, "run", CC="./aliascc", code=7)
    state = d / ".sf-v3/app/history.sf3"
    prior = state.read_bytes()
    ccfile.write_text('#!/bin/sh\nn=1\nif test -e count; then n=$(($(cat count)+1)); fi\necho "$n" >count\nexec gcc -DVALUE=$n "$@"\n')
    assert "verification mismatch" in build(d, "verify", CC="./aliascc", code=1).stderr
    assert result(d) == 7 and state.read_bytes() == prior
    print("Toolchain: invocation alias and nondeterministic compiler OK")


def negative(base):
    for cache in [[], ["--cache"]]:
        for j, test in enumerate(['#if __has_include("x.h")',
                                  '#define OPT "x.h"\n#if __has_include(OPT)',
                                  '#if __has_include( /* tag */ "x.h")']):
            d = workspace(base, f"lookup-{j}-{len(cache)}")
            (d / "src/main.c").write_text(test + '\n#include "x.h"\n#else\n#define N 1\n#endif\nint main(void){return N;}\n')
            h = d / "src/x.h"
            for value in (1, 2, 1):
                if value == 2:
                    h.write_text("#define N 2\n")
                elif h.exists():
                    h.unlink()
                build(d, *cache)
                assert result(d) == value, (test, cache, value)
                assert stats(d, *cache)["started"] == 0
    print("Negative lookups: literal, macro and comment with and without cache OK")


def parallel(base):
    d = workspace(base, "parallel")
    for j in range(12):
        (d / f"src/code {j} #$ é.c").write_text(f"int f{j}(void){{return {j};}}\n")
    (d / "src/main.c").write_text("int main(void){return 0;}\n")
    procs = [sp.Popen([base / "driver", "-j3", "--json", "--stats"], cwd=d, text=True,
                      stderr=sp.PIPE, env={**os.environ, "CC": "gcc"}) for _ in range(5)]
    started, reused = 0, 0
    for p in procs:
        log = p.communicate(timeout=40)[1]
        assert p.returncode == 0, log
        active = 0
        for line in log.splitlines():
            e = json.loads(line)
            active += (e["event"] == "start") - (e["event"] == "finish")
            assert 0 <= active <= 3
            if e["event"] == "stats":
                started += e["started"]
                reused += e["reused"]
        assert active == 0
    assert (started, reused) == (14, 56), (started, reused)
    print("Concurrent builds: 5 processes, 14 starts, 56 reuses, -j3 OK")


def archive(base):
    d = workspace(base, "archive")
    (d / "lib").mkdir()
    (d / "src/main.c").write_text("int answer(void);int main(void){return answer();}\n")
    for i in [1, 5]:
        (d / "lib/a.c").write_text(f"int answer(void){{return {i};}}\n")
        run(["gcc", "-c", "lib/a.c", "-o", "lib/a.o"], d)
        run(["ar", "rcs", "lib/answer.a", "lib/a.o"], d)
        assert stats(d, WITH_LIB="1")["started"] == (2 if i == 1 else 1)
        assert result(d) == i
    print("Archive: explicit link dependency OK")


def starter_examples(base):
    for name in ("hello", "library"):
        example = ROOT / "examples" / name
        d = base / (name + "-example")
        shutil.copytree(example / "src", d / "src")
        if name == "library":
            shutil.copytree(example / "include", d / "include")
        driver = name + "-build"
        source = d / (driver + ".c")
        shutil.copyfile(example / "build.c", source)
        run([*cc, *flags, source, "-o", d / driver], d)
        env = {**os.environ, "CC": "gcc"}
        if name == "hello":
            assert run(["./" + driver, "test", "--list"], d, env=env).stdout.splitlines() == [
                "smoke", "greeting"]
            assert "PASS greeting" in run(["./" + driver, "test", "greeting"], d, env=env).stderr
        else:
            run(["./" + driver, "sum"], d, env=env)
            assert (d / "bin/libsum.a").exists() and not (d / "bin/demo").exists()
            assert "2 reused, 2 executed" in run(["./" + driver], d, env=env).stderr
            assert run(["./bin/demo"], d).stdout.strip() == "42"
            assert "4 reused, 0 executed" in run(["./" + driver], d, env=env).stderr
            assert run(["./" + driver, "run", "demo"], d, env=env).stdout.strip() == "42"
            assert "PASS smoke" in run(["./" + driver, "test", "smoke"], d, env=env).stderr
        run(["./" + driver, "clean"], d, env=env)
        assert not any(d.rglob("*.o")) and not (d / "bin/demo").exists()
    print("Starter recipes: named tests, static archive, selective build and clean OK")


def native_example(base):
    d = base / "native-example"
    shutil.copytree(ROOT / "examples" / "native" / "src", d / "src")
    driver = "native-build"
    source = d / (driver + ".c")
    shutil.copyfile(ROOT / "examples" / "native" / "build.c", source)
    run([*cc, *flags, source, "-o", d / driver], d)
    env = {**os.environ, "CC": "gcc"}
    for number, starts in [(42, 5), (42, 0), (37, 4)]:
        (d / "src/number.txt").write_text(f"{number}\n")
        out = run(["./" + driver], d, env=env).stderr
        assert f"{starts} executed, 0 failed" in out, out
        assert run(["./bin/app"], d).stdout.strip() == str(number)
    def cli(*args):
        return run(["./" + driver, *args], d, env=env)

    assert "3 reusable" in cli("why", "answer").stderr
    assert "3 reused" in cli("answer", "--fast").stderr
    assert cli("run", "app").stdout.strip() == "37"
    assert "PASS smoke" in cli("test").stderr
    assert "gen/answer.h" in list(map(json.loads, cli("targets").stdout.splitlines()))
    assert len(json.loads(cli("compdb").stdout)) == 2
    assert len(list(map(json.loads, cli("provenance", "app").stdout.splitlines()))) == 6
    assert "gen/answer.c" in cli("graph").stdout
    assert "gen/answer.c" in cli("impact", "--", "src/number.txt").stdout
    assert "gen/answer.c" in cli("consumers", "--", "src/number.txt").stdout
    assert "Sources" in cli("doctor").stdout
    assert len(cli("watch", "--rounds=2", "--interval-ms=1").stderr.splitlines()) == 1
    profile = "--profile=debug"
    assert cli("run", profile, "app", "--compdb").stdout.strip() == "37"
    database = json.loads((d / "compile_commands.json").read_text())
    assert database == json.loads(cli("compdb", profile).stdout)
    assert all(row["output"].startswith(".sf-native.debug.out/") for row in database)
    cli("certify", profile, "--", "cert")
    cli("check-certificate", profile, "--", "cert")
    cli("clean", profile)
    assert not (d / ".sf-native.debug.out/gen/answer.h").exists()
    assert (d / "gen/answer.h").is_file() and (d / "bin/app").is_file()
    run(["./" + driver, "verify"], d, env=env)
    run(["./" + driver, "clean"], d, env=env)
    assert not (d / "bin/app").exists() and not (d / "gen/answer.h").exists()
    print("Native example: 5 cold starts, 0 unchanged, 4 on edit, verify and clean OK")


def cache_snapshot(root):
    return {p.relative_to(root): (p.stat().st_mtime_ns, p.read_bytes())
            for p in root.rglob("*") if p.is_file()}


def cache_options(root, scope="gcc-demo-v1"):
    return [f"--shared-cache={root}", f"--cache-scope={scope}"]


def cached_project(base, label, n=15):
    d = workspace(base, label)
    (d / "src/main.c").write_text("int f(void); int main(void){return f();}\n")
    (d / "src/f.c").write_text('#include "value.h"\nint f(void){return VALUE;}\n')
    (d / "src/value.h").write_text(f"#define VALUE {n}\n")
    return d


def shared_builds(base):
    cache = base / "store with spaces"
    cfg = cache_options(cache)
    a = cached_project(base, "cache-origin")
    assert stats(a, "plan", *cfg)["pending"] == 3 and not cache.exists()
    build(a, "graph", *cfg)
    assert not cache.exists() and not (a / ".sf-v3").exists()
    for bad in (["--cache-read-only"], ["--shared-cache=relative", "--cache-scope=x"],
                ["--cache-scope="], [cfg[0]], [cfg[0], "--cache-scope="]):
        build(a, *bad, code=2)
    first = stats(a, *cfg)
    assert (first["started"], first["shared_misses"], first["shared_stores"]) == (3, 3, 3), first
    app = (a / "app").read_bytes()
    before = cache_snapshot(cache)
    assert len([p for p in before if p.parent.name != "locks"]) == 8, before.keys()
    for p in (cache / "sf3-v1/cas").iterdir():
        assert p.name == hashlib.blake2b(p.read_bytes(), digest_size=32).hexdigest()
    # Copy only the shared store. Its absolute path is not part of the key.
    replica = base / "replica"
    shutil.copytree(cache, replica)
    options = [*cache_options(replica), "--cache-read-only"]
    b = cached_project(base, "cache-consumer")
    cold = stats(b, *options)
    assert (cold["started"], cold["shared_hits"], cold["restored"], cold["commits"]) == (0, 3, 3, 1), cold
    assert (b / "app").read_bytes() == app and result(b) == 15
    hot = stats(b, *options)
    assert (hot["reused"], hot["shared_hits"], hot["commits"]) == (3, 0, 0)
    assert stats(b, "rebuild", "--fast")["started"] == 3
    recovered = stats(b, *options)
    assert recovered["shared_hits"] == 3 and not recovered["started"], recovered
    assert stats(b, *options)["reused"] == 3 and cache_snapshot(replica) == before
    impact = build(b, "impact", *options, "--", "src/value.h").stdout.splitlines()
    assert len(impact) == 2 and all(json.loads(line)["event"] == "affected" for line in impact)
    build(b, "clean", *options)
    assert not (b / "app").exists()
    (b / "src/value.h").write_text("#define VALUE 23\n")
    edit = stats(b, *options)
    assert edit["started"] == 2 and edit["shared_hits"] == 1 and result(b) == 23, edit
    assert edit["shared_stores"] == 0 and cache_snapshot(replica) == before
    (b / "src/value.h").write_text("#define VALUE 15\n")
    again = stats(b, *options)
    assert again["shared_hits"] == 2 and not again["started"] and result(b) == 15
    other = stats(b, *cache_options(replica, "incompatible"), "--cache-read-only")
    assert other["started"] == 3 and not other["shared_hits"], other
    assert stats(b, *options, SOURCE_DATE_EPOCH="1234")["started"] == 3
    assert stats(b, "verify", *options)["started"] == 6
    assert stats(b, "rebuild", *options)["started"] == 3
    assert cache_snapshot(replica) == before
    d = cached_project(base, "cache-bad")
    (d / "src/main.c").write_text("int main(void){return missing();}\n")
    failed_cache = base / "not-published"
    failed = stats(d, *cache_options(failed_cache), "-k", code=1)
    assert failed["commits"] == 0 and failed["shared_stores"] == 0 and not failed_cache.exists()
    print("Shared GCC: copied store, 3 cold hits, depfiles, edits, scope, readonly and commit barrier OK")


def shared_corruption(base):
    original = base / "store with spaces"
    for variant in ("checksum", "truncated", "wrong-key", "invalid-deps", "tampered-cas", "missing-cas"):
        cache = base / ("cache-" + variant)
        shutil.copytree(original, cache)
        records = cache / "sf3-v1"
        actions = sorted((records / "actions").iterdir())
        if variant == "checksum":
            data = bytearray(actions[0].read_bytes())
            data[-1] ^= 1
            actions[0].write_bytes(data)
        elif variant == "truncated":
            actions[0].write_bytes(b"SF3A")
        elif variant == "wrong-key":
            actions[0].write_bytes(actions[1].read_bytes())
        elif variant == "invalid-deps":
            hint = next((records / "deps").iterdir())
            hint.write_bytes(hint.read_bytes()[:40] + b"\xff" * 48)
        elif variant == "tampered-cas":
            next((records / "cas").iterdir()).write_bytes(b"corrupt")
        else:
            next((records / "cas").iterdir()).unlink()
        a = cached_project(base, "recover-" + variant)
        cfg = cache_options(cache)
        fallback = stats(a, *cfg)
        assert fallback["started"] == 1 and fallback["shared_hits"] == 2 and result(a) == 15, (variant, fallback)
        assert (a / "app").read_bytes() == (base / "cache-origin/app").read_bytes()
        b = cached_project(base, "repaired-" + variant)
        assert stats(b, *cfg)["shared_hits"] == 3
        assert not list(cache.rglob("*.sf-tmp.*"))
    cache = base / "inaccessible"
    cache.write_text("not a directory")
    d = cached_project(base, "fallback")
    assert stats(d, *cache_options(cache))["started"] == 3 and cache.read_text() == "not a directory"
    assert result(d) == 15
    print("Shared integrity: bad checksums, swapped keys, truncated records, bad hints, lost blobs and unavailable store OK")


def cache_profiles(base):
    d = cached_project(base, "toggle-cache")
    cfg = [*cache_options(base / "empty-ro"), "--cache-read-only"]
    assert [stats(d, *opts)["started"] for opts in [[], [], cfg, cfg, []]] == [3, 0, 0, 0, 0]
    assert not (base / "empty-ro").exists()
    build(d, "--cache-group", code=2)
    d = cached_project(base, "exe-suffix")
    for ext in ("exe", "EXE"):
        name = "demo.app." + ext
        out = "demo.app.release." + ext
        lines = build(d, "targets", "--profile=release", SF_TEST_OUTPUT=name).stdout.splitlines()
        assert json.loads(lines[-1]) == out
        build(d, "run", "--profile=release", SF_TEST_OUTPUT=name, code=15)
    print("Profiles: stable local identity, readonly toggle and executable suffix OK")



def shared_hints(base):
    store = base / "hints"
    opt = [*cache_options(store), "--cache-group"]
    def variant(name, i):
        p = cached_project(base, name)
        (p / "src/value.h").write_text(f'#include "v{i}.h"\n')
        for j in range(5):
            (p / f"src/v{j}.h").write_text(f"#define VALUE {j+1}\n")
        return p
    writers = [variant(f"variant-{i}", i) for i in range(4)]
    procs = [sp.Popen([base / "driver", "rebuild", *opt, "--stats", "--json"], cwd=d,
                      text=True, stderr=sp.PIPE, env={**os.environ, "CC":"gcc"}) for d in writers]
    for child in procs:
        log = child.communicate(timeout=60)[1]
        assert child.returncode == 0 and json.loads(log.splitlines()[-1])["shared_stores"] == 3, log
    # Last writer wins. One variant has a complete hit, and the other three
    # must compile the affected translation unit and revalidate the link.
    starts = []
    for i in range(4):
        p = variant(f"consumer-{i}", i)
        q = stats(p, *opt, "--cache-read-only")
        assert q["shared_hits"] + q["started"] == 3 and result(p) == i + 1, q
        starts.append(q["started"])
    assert sorted(starts) == [0, 1, 1, 1], starts
    assert stats(variant("variant-4", 4), *opt)["started"] == 2
    assert stats(variant("variant-4-hit", 4), *opt)["shared_hits"] == 3
    for path in [store, *store.rglob("*")]:
        assert path.stat().st_mode & 0o7777 == (0o2770 if path.is_dir() else 0o660), path
    hints = list((store / "sf3-v1/deps").iterdir())
    assert len(hints) == 2 and all(int.from_bytes(p.read_bytes()[40:44], "little") == 1 for p in hints)
    # A dependency index may contain multiple candidate lists. Read the
    # newest, check the complete checksum, and never trust a damaged suffix.
    index = next(p for p in hints if b"src/v4.h" in p.read_bytes())
    body = index.read_bytes()[:-32]
    old = body[:40] + (2).to_bytes(4, "little") + body[44:] + body[44:].replace(b"v4.h", b"v0.h")
    signed = old + hashlib.blake2b(old, digest_size=32).digest()
    index.write_bytes(signed)
    assert stats(variant("multiple-lists", 4), *opt, "--cache-read-only")["shared_hits"] == 3
    bad = bytearray(signed)
    bad[-33] ^= 1
    index.write_bytes(bad)
    assert stats(variant("multiple-corrupt", 4), *opt)["started"] == 1
    assert index.read_bytes()[:-32] == body
    print("Single dependency list: competing writers, multi-list index, damaged suffix, repair and group modes OK")



def include_roots(base):
    external = base / "external"
    external.mkdir()
    for i, arg in enumerate(["-Iinclude/", "-I../external", "-I"+str(external), "-I..", "absolute-inside"]):
        p = workspace(base, "root-" + str(i))
        (p / "include").mkdir()
        if arg == "absolute-inside":
            arg = "-I" + str(p / "include")
        env = {"SF_TEST_FLAG": arg}
        header = ((base if i==3 else external) if 1<=i<=3 else p/"include") / "opt.h"
        (p/"src/main.c").write_text('#if __has_include(<opt.h>)\n#include <opt.h>\n#else\n'
                                   '#define RET 1\n#endif\nint main(void){return RET;}\n')
        assert stats(p, **env)["started"]==2 and result(p)==1
        assert stats(p, **env)["started"] == (1 if i==3 else 0)
        header.write_text("#define RET 7\n")
        assert stats(p, **env)["started"]==2 and result(p)==7
        header.unlink()
        assert stats(p, **env)["started"]==2 and result(p)==1
    (p/"-").write_text("file")
    assert stats(p, "plan", SF_TEST_FLAG="-I-")["pending"] > 0
    print("Includes: -I-, inside/absolute/sibling/parent roots and optional headers OK")
    for i, name in enumerate(["h:a.h", "h\\a.h", "a b.h"]):
        config = cache_options(base / f"escaped-{i}")
        for j in [0,1]:
            p = workspace(base, f"esc-{i}-{j}")
            (p / "src/main.c").write_text(f'#include "{name}"\nint main(void){{return VALUE;}}\n')
            header = p / "src" / name
            header.write_text("#define VALUE 3\n")
            q = stats(p, *config)
            assert q["shared_hits"]==2*j and result(p)==3, q
            assert stats(p, *config)["reused"] == 2
            if j:
                header.write_text("#define VALUE 6\n")
                assert stats(p, *config)["started"]==2 and result(p)==6
    print("GCC depfiles with literal colon, backslash and space, checkpoint, hints OK")


def shared_parallel(base):
    cache = base / "parallel-cache"
    cfg = cache_options(cache)
    workspaces = [cached_project(base, "simultaneous-" + str(i)) for i in range(6)]
    procs = [sp.Popen([base / "driver", "rebuild", "-j2", "--stats", "--json", *cfg], cwd=d,
                      text=True, stderr=sp.PIPE, env={**os.environ, "CC": "gcc"}) for d in workspaces]
    for d, child in zip(workspaces, procs):
        log = child.communicate(timeout=60)[1]
        assert child.returncode == 0 and result(d) == 15, log
        report = json.loads(log.splitlines()[-1])
        assert report["started"] == report["shared_stores"] == 3, log
    assert not list(cache.rglob("*.sf-tmp.*")) and len([p for p in cache_snapshot(cache) if p.parent.name != "locks"]) == 8
    d = cached_project(base, "simultaneous-reader")
    assert stats(d, *cfg)["shared_hits"] == 3 and result(d) == 15
    print("Shared concurrency: 6 writers, 1 cold reader and no temporary files OK")


def shared_inputs(base):
    cfg = cache_options(base / "cache-cc")
    for i in range(3):
        d = cached_project(base, "wrapper-" + str(i))
        wrapper = d / "tool"
        wrapper.write_text('#!/bin/sh\n' + ('# new\n' if i == 2 else '') + 'exec gcc "$@"\n')
        wrapper.chmod(0o755)
        report = stats(d, *cfg, CC="./tool")
        assert report["shared_hits"] == (3 if i == 1 else 0), report
        assert result(d) == 15
    cfg = cache_options(base / "optional-cache")
    for i, value in enumerate([None, 31, None, 33, 31]):
        d = workspace(base, "lookup-" + str(i))
        (d / "src/main.c").write_text('#if __has_include("optional.h")\n#include "optional.h"\n'
                                       '#else\n#define N 4\n#endif\nint main(void){return N;}\n')
        if value is not None:
            (d / "src/optional.h").write_text(f"#define N {value}\n")
        report = stats(d, *cfg)
        assert report["shared_hits"] == (2 if i in [2, 4] else 0), report
        assert result(d) == (value or 4)
    print("Shared identity: executable bytes, negative lookups and header variants OK")


def remote_cli(base):
    d = workspace(base, "pool")
    (d / "src/main.c").write_text("int f(void); int main(void){return f();}\n")
    (d / "src/f.c").write_text("int f(void){return 13;}\n")
    pool = ["--worker=a,1", "--worker=b,1", "--executor-id=env1", "--ssh=./test-ssh"]
    guard = d / ".sf-v3/app/pending"
    assert stats(d, "plan", *pool)["pending"] == 3 and not (d / ".sf-v3").exists()
    for options in (
        ["--worker=bad,0", "--executor-id=x"],
        ["--worker=local,1"],
        ["--executor-id=x"],
        ["distributed"],
        ["clean", *pool],
        ["targets", *pool],
        ["--worker=-x,1", "--executor-id=x"],
        ["--confirm-stopped=bogus"],
        ["--workspace=relative", *pool, "recover"],
    ):
        build(d, *options, code=2)
    for options in (["--worker=a,2", *pool], [*pool, "--workspace=/a/../b"]):
        build(d, *options, code=1)
    assert not guard.exists()
    ssh = d / "test-ssh"
    ssh.write_text("#!/bin/sh\nexit 255\n")
    ssh.chmod(0o755)
    rep = stats(d, "distributed", *pool, "-j9", "-k", code=1)
    assert rep["remote_uncertain"] == rep["remote_dispatches"] == 2 and rep["commits"] == 0
    tickets = sorted(str(p.relative_to(d)) for p in guard.iterdir())
    assert len(tickets) == 2 and not (d / "app").exists()
    for cmd in ["build", "plan", "clean", "verify"]:
        build(d, cmd, code=1)
    inspect = build(d, "recover", code=3)
    assert [json.loads(s)["path"] for s in inspect.stdout.splitlines()[:-1]] == tickets
    flags = ["--confirm-stopped=" + p for p in tickets]
    build(d, "recover", flags[0], "--confirm-stopped=wrong", code=3)
    assert len(list(guard.iterdir())) == 2
    build(d, "recover", *flags)
    assert not list(guard.iterdir())
    build(d, "recover")
    ssh.write_text('#!/bin/sh\nfor last do :; done\nexec /bin/sh -c "$last"\n')
    cache = cache_options(base / "pool-cache")
    rep = stats(d, "distributed", *pool, *cache)
    assert rep["remote_dispatches"] == rep["shared_stores"] == 3 and result(d) == 13
    assert not list(guard.iterdir())
    before = (d / ".sf-v3/app/history.sf3").read_bytes()
    (d / "src/f.c").write_text("#error deliberate failure\n")
    rep = stats(d, *pool, code=1)
    assert rep["remote_uncertain"] == 0 and not list(guard.iterdir())
    assert (d / ".sf-v3/app/history.sf3").read_bytes() == before and result(d) == 13
    (d / "src/f.c").write_text("int f(void){return 13;}\n")
    ssh.unlink()
    rep = stats(d, *pool)
    assert rep["reused"] == 3 and rep["remote_dispatches"] == 0
    fresh = workspace(base, "offline")
    for source in (d / "src").iterdir():
        shutil.copyfile(source, fresh / "src" / source.name)
    rep = stats(fresh, *pool, *cache, "--cache-read-only")
    assert rep["shared_hits"] == 3 and rep["started"] == 0 and result(fresh) == 13
    assert not (fresh / ".sf-v3/app/pending").exists()
    print(
        "Pool CLI: disconnects, fenced commands, recovery, rollback, offline reuse and shared hits OK"
    )


def msvc_fixture(base):
    d = workspace(base, "cl-json")
    cl = d / "cl-fixture"
    cl.write_text(r"""#!/usr/bin/env python3
import json, os, sys
from pathlib import Path
args = sys.argv[1:]
src = next(a for a in args if a.endswith('.c'))
out = Path(next(a[3:] for a in args if a.startswith('/Fo')))
dep = Path(args[args.index('/sourceDependencies')+1])
assert '/nologo' in args and '/c' in args
def win(name):
    return str(Path(name).absolute()).replace('/', '\\')
inc = 'src/acento é 🚀.h'
obj = {'Source':win(src), 'Includes':[win(inc)], 'PCH':win('src/header.pch'),
       'ProvidedModule':'', 'ImportedModules':[], 'ImportedHeaderUnits':[]}
mode = os.getenv('SF_FIXTURE')
if mode == 'source': obj['Source'] = win(inc)
if mode == 'modules': obj['ImportedModules'] = ['future']
if mode == 'pch': obj['PCH'] = win('db-missing')
if mode == 'missing': del obj['Includes']
if mode == 'unknown': obj['Other'] = []
j = json.dumps({'Version':'1.2', 'Data':obj})
if mode == 'dup': j = j.replace('"Includes":', '"Includes": [], "Includes":')
if mode == 'bad-escape': j = j.replace('acento',r'\ud800')
if mode == 'trailing': j += 'xyz'
if mode == 'short': j = j[:-1]
if mode == 'version': j = j.replace('1.2','9.0')
dep.write_bytes(b'\xef\xbb\xbf'+j.encode())
out.write_bytes(Path(inc).read_bytes()+Path('src/header.pch').read_bytes())
""")
    cl.chmod(0o755)
    ld = d / "link-fixture"
    ld.write_text(r"""#!/bin/sh
set -eu
test "$1" = /NOLOGO
dest=${2#/OUT:}
cat "$3" > "$dest"
chmod +x "$dest"
""")
    ld.chmod(0o755)
    (d / "src/main.c").write_text("int main(void){return 0;}")
    h = d / "src/acento é 🚀.h"
    h.write_bytes(b"A")
    pch = d / "src/header.pch"
    pch.write_bytes(b"B")
    opts = ["--driver=msvc", "--cc=./cl-fixture", "--linker=./link-fixture", "--toolchain-id=sdk1"]
    cache = cache_options(base / "cl-cache")
    first = stats(d, *opts, *cache)
    assert first["started"] == first["shared_stores"] == 2 and (d / "app").read_bytes() == b"AB"
    assert stats(d, *opts)["reused"] == 2
    build(d, "certify", *opts, *cache, "--", "cl.sf3c")
    build(d, "check-certificate", *opts, *cache, "--", "cl.sf3c")
    other = workspace(base, "cl-replica")
    shutil.copytree(d / "src", other / "src", dirs_exist_ok=True)
    for tool in (cl, ld):
        shutil.copy2(tool, other / tool.name)
    assert stats(other, *opts, *cache)["shared_hits"] == 2 and (other / "app").read_bytes() == b"AB"
    h.write_bytes(b"C")
    build(d, "check-certificate", *opts, *cache, "--", "cl.sf3c", code=3)
    assert stats(d, *opts)["started"] == 2 and (d / "app").read_bytes() == b"CB"
    pch.write_bytes(b"D")
    assert stats(d, *opts)["started"] == 2 and (d / "app").read_bytes() == b"CD"
    assert stats(d, *opts, "--toolchain-id=sdk2")["started"] == 2
    old = (d / ".sf-v3/app/history.sf3").read_bytes()
    for mode in (
        "source",
        "modules",
        "pch",
        "missing",
        "unknown",
        "dup",
        "bad-escape",
        "trailing",
        "short",
        "version",
    ):
        rep = stats(d, "rebuild", *opts, code=1, SF_FIXTURE=mode)
        assert rep["commits"] == 0 and rep["failed"] == 1, (mode, rep)
        assert (d / ".sf-v3/app/history.sf3").read_bytes() == old and (
            d / "app"
        ).read_bytes() == b"CD"
        assert not list(d.rglob("*.sf-tmp.*"))
    for driver, cc_name in (("msvc", "cl"), ("clang-cl", "clang-cl")):
        cmd = "--driver=" + driver
        (info,) = json.loads(build(d, "compdb", cmd, "--profile=release").stdout)
        argv = info["arguments"]
        assert (
            argv[0] == cc_name
            and "/Fo" + info["output"] in argv
            and info["output"].endswith(".obj")
        )
        assert "/O2" in argv and not any(
            "{" in x or "Dependencies" in x or "/clang:-M" in x for x in argv
        )
        build(d, cmd, "--profile=sanitize", code=2)
    print(
        "MSVC fixture: BOM/Unicode, source, PCH, invalid JSON, rollback, shared reuse, CL compdb OK"
    )


def certificates(base):
    d = workspace(base, "certificates")
    path = d / "app.sf3c"
    source = d / "src/main.c"
    header = d / "src/number.h"
    source.write_text('#include "number.h"\nint main(void){return ANSWER;}\n')
    header.write_text("#define ANSWER 17\n")
    history = d / ".sf-v3/app/history.sf3"

    def issue(*options, code=0):
        return build(d, "certify", *options, "--", path.name, code=code)

    def check(*options, code=0):
        response = build(d, "check-certificate", "--json", *options, "--", path.name, code=code)
        events = [
            json.loads(line)
            for line in response.stderr.splitlines()
            if line.startswith('{"schema":3,')
        ]
        assert not any(row["event"] in ("start", "commit", "restore", "dispatch") for row in events)
        assert events[-1]["status"] == {0: "valid", 3: "pending", 1: "error"}[code]
        return events

    def provenance(*options, **kw):
        return [
            json.loads(line) for line in build(d, "provenance", *options, **kw).stdout.splitlines()
        ]

    def snapshot():
        return {
            p.relative_to(d): (p.stat().st_mtime_ns, p.stat().st_ino, p.read_bytes())
            for p in d.rglob("*")
            if p.is_file()
        }

    assert all(not p["history"] and p["action_equal"] is None for p in provenance())
    issue(code=3)
    assert not path.exists() and not history.parent.exists()
    assert stats(d, "--cache")["started"] == 2
    issue()
    valid = path.read_bytes()
    assert valid.startswith(b"SF3C\x01\0\0\0") and not b"SFD1" in valid
    before = snapshot()
    check()
    a, b = provenance()
    assert all(q["predicted_current"] and q["history"] and q["origin"] == "local" for q in [a, b])
    assert a["action_equal"] and b["result_equal"] and a["incidences_current"]
    assert (
        a["historical_action"] == a["current_action"]
        and a["historical_result"] == a["current_result"]
    )
    assert "src/number.h" in a["discovered_current"] and "argv" not in a
    assert len(provenance("--", ".sf-v3/app.obj/main.c.o")) == 1
    assert "argv" in provenance("--show-argv")[0]
    assert before == snapshot()
    issue()
    assert path.read_bytes() == valid
    for target in ["src/out.sf3c", "app", ".sf-v3/app/history.sf3", ".sf-v3/app/session.lock"]:
        build(d, "certify", "--", target, code=1)
    build(d, "check-certificate", code=2)
    build(d, "check-certificate", "--", "x", "y", code=2)
    build(d, "build", "--show-argv", code=2)
    build(d, "certify", "--", "../forbidden", code=2)
    foreign = d / "foreign"
    foreign.write_text("keep")
    build(d, "certify", "--", "foreign", code=1)
    assert foreign.read_text() == "keep"
    old = history.read_bytes()
    history.write_bytes(b"damaged")
    check()
    issue(code=1)
    assert history.read_bytes() == b"damaged" and path.read_bytes() == valid
    history.unlink()
    check()
    assert not history.exists()
    history.write_bytes(old)
    check("--toolchain-id=different", code=3)
    check("--worker=local,1", "--executor-id=other", code=3)
    check(*cache_options(base / "different-scope"), code=3)
    assert not (base / "different-scope").exists()
    assert provenance("--toolchain-id=different")[0]["coordinate"] == "toolchain"
    assert provenance("--worker=local,1", "--executor-id=other")[0]["coordinate"] == "executor"
    assert provenance(PATH=os.environ["PATH"] + ":/unlikely")[0]["coordinate"] == "environment"
    flags = provenance(SF_TEST_FLAG="-DPRIVATE=not-for-the-log")
    assert flags[0]["coordinate"] == "argv" and "not-for-the-log" not in json.dumps(flags)
    (d / "src/extra.h").write_text("// new lookup name")
    assert provenance()[0]["coordinate"] == "search"
    check(code=3)
    (d / "src/extra.h").unlink()
    header.write_text("#define ANSWER 19\n")
    changed, blocked = provenance()
    assert changed["coordinate"] == "discovery" and changed["cause_path"] == "src/number.h"
    assert changed["old_digest"] != changed["new_digest"] and not changed["action_equal"]
    assert not changed["incidences_current"] and changed["discovered_current"] == []
    assert "src/number.h" in changed["historical_discovered"]
    assert (
        blocked["producer"] == 0
        and blocked["root_path"] == "src/number.h"
        and blocked["action_equal"] is None
    )
    trace = build(d, "why", "--json", "--", "app")
    causes = [x for x in map(json.loads, trace.stderr.splitlines()) if x["event"] == "explain"]
    assert len(causes) == 2 and causes[-1]["root_coordinate"] == "discovery"
    check(code=3)
    issue(code=3)
    assert valid == path.read_bytes() and history.read_bytes() == old and result(d) == 17
    header.unlink()
    assert provenance()[0]["new_digest"] is None
    check(code=3)
    header.write_text("#define ANSWER 17\n")
    check()
    (d / "app").write_bytes(b"modified")
    assert provenance()[1]["coordinate"] == "output"
    check(code=3)
    assert stats(d, "--cache")["restored"] == 1
    check()

    # Recompute the checksum on malformed fields to reach the bounded structural parser.
    def changed32(buf, at, n):
        data = buf[:-32]
        body = data[:at] + n.to_bytes(4, "little") + data[at + 4 :]
        return body + hashlib.blake2b(body, digest_size=32).digest()

    def read32(at):
        return int.from_bytes(valid[at : at + 4], "little")

    n = read32(40)
    at = 44
    for _ in range(n):
        at += 4 + read32(at)
    row = at + 4
    for corrupt in [
        old,
        valid[:19],
        valid[:-1],
        valid + b"tail",
        valid[:-1] + bytes([valid[-1] ^ 1]),
        changed32(valid, 40, 2**32 - 1),
        changed32(valid, 44, 0),
        changed32(valid, at, 0),
        changed32(valid, row, n),
        changed32(valid, row + 4, 99),
        changed32(valid, row + 104, 2**32 - 1),
    ]:
        path.write_bytes(corrupt)
        assert any(x.get("diagnostic") == "certificate" for x in check(code=1))
    path.write_bytes(valid)
    check()
    # A checkpoint without the optional diagnostics must still support reuse
    # and certificate issuance. A changed action has no finer cause to report.
    aux = old.index(b"SFD1")
    body = old[:aux - 4] + bytes(4)
    history.write_bytes(body + hashlib.blake2b(body, digest_size=32).digest())
    assert all(p["origin"] == "unknown" and p["predicted_current"] for p in provenance())
    assert stats(d, "--cache")["reused"] == 2
    issue()
    check()
    header.write_text("#define ANSWER 19\n")
    assert provenance()[0]["coordinate"] == "action"
    header.write_text("#define ANSWER 17\n")
    history.write_bytes(old)
    for at in (aux + 4, aux + 8, aux + 12 + 8 * 32):
        history.write_bytes(changed32(old, at, 2**32 - 1))
        events = build(d, "plan", "--json", code=1).stderr.splitlines()
        assert json.loads(events[-1])["diagnostic"] == "checkpoint"
        check()
    history.write_bytes(old)
    # Distinguish the last accepted import from a remote dispatch.
    cache = cache_options(base / "origins")
    stats(d, "rebuild", *cache)
    other = workspace(base, "imported")
    shutil.copyfile(source, other / "src/main.c")
    shutil.copyfile(header, other / "src/number.h")
    assert stats(other, *cache)["shared_hits"] == 2
    rows = build(other, "provenance", *cache).stdout.splitlines()
    assert all(json.loads(x)["origin"] == "shared-cache" for x in rows)
    assert provenance(*cache_options(base / "other-folder"))[0]["predicted_current"]
    assert provenance(*cache_options(base / "origins", "new-scope"))[0]["coordinate"] == "scope"
    fake = d / "transport"
    fake.write_text('#!/bin/sh\nfor cmd do :; done\nexec sh -c "$cmd"\n')
    fake.chmod(0o755)
    pool = ["--worker=builder,1", "--executor-id=E", "--ssh=./transport"]
    assert stats(d, *pool)["remote_dispatches"] == 2
    fake.unlink()
    assert all(x["origin"] == "ssh" and x["worker"] == "builder" for x in provenance(*pool))
    issue(*pool)
    check(*pool)
    assert stats(d, *pool)["reused"] == 2
    print(
        "Certificates: independent checks, stale cases, malformed wire/aux, causes, redaction and local/SSH/shared provenance OK"
    )


def differential(base):
    d = workspace(base, "oracle")
    (d / "src/main.c").write_text("int f(void);int main(void){return f();}\n")
    src = d / "src/f.c"
    head = d / "src/value.h"
    head.write_text("#define X 3\n")
    rng = random.Random(31)
    for i in range(args.rounds):
        if not i or rng.getrandbits(1):
            src.write_text('#include "value.h"\nint f(void){return X+' + str(rng.randrange(90)) + ';}\n')
        else:
            head.write_text(f"#define X {rng.randrange(90)}\n")
        if i and i % 5 == 0:
            (d / ".sf-v3/app.obj/f.c.o").write_bytes(b"corrupt")
        if i and i % 7 == 0:
            (d / "app").unlink()
        build(d, "--cache", "-j3")
        # Use the same lexical object order as the adapter. Link order affects ELF bytes.
        run(["gcc", "src/f.c", "src/main.c", "-o", "reference"], d)
        assert (d / "app").read_bytes() == (d / "reference").read_bytes(), i
        assert stats(d, "--cache")["reused"] == 3
    print(f"Oracle: {args.rounds} byte comparisons with fresh GCC builds and {args.rounds} no-ops OK")


if __name__ == "__main__":
    run([sys.executable, "tools/amalgamate.py", "--check"], ROOT)
    print(run([sys.executable, "tests/cli_ux.py", *cc], ROOT).stdout, end="")
    with tempfile.TemporaryDirectory(prefix="sf3-") as tmp:
        work = Path(tmp)
        run([*cc, *flags, ROOT / "tests/driver.c", "-o", work / "driver"], ROOT)
        programs = work / "bin"
        programs.mkdir()
        for source in sorted((ROOT / "tests/integration").glob("*.c")):
            binary = programs / source.stem
            run([*cc, *flags, source, "-o", binary], ROOT)
            stage = work / (source.stem + "-test")
            stage.mkdir()
            print(run([binary], stage).stdout, end="")
            if source.stem in {"outputs", "shared_cache", "publication"}:
                assert not list(stage.rglob("*.sf-tmp.*"))
        coverage = any(flag in ("--coverage", "-fprofile-arcs") for flag in cc)
        for name, dumpbase, opts in [("kqueue", "kqueue", []),
                                     ("kqueue-old", "kqueue_old", ["-DOLD_UDATA"])]:
            unique = ["-dumpbase", dumpbase] if coverage else []
            run([*cc, *flags, *opts, *unique, ROOT/"tests/platform/kqueue_sim.c",
                 "-o", work/name], ROOT)
            print(run([work/name], work).stdout, end="")
        cli_feedback(work)
        fast_mode(work)
        certificates(work)
        remote_cli(work)
        msvc_fixture(work)
        cache_profiles(work)
        shared_hints(work)
        include_roots(work)
        shared_builds(work)
        shared_corruption(work)
        shared_parallel(work)
        shared_inputs(work)
        regression(work)
        wrappers(work)
        negative(work)
        parallel(work)
        archive(work)
        starter_examples(work)
        native_example(work)
        differential(work)
        if args.scale:
            run([*cc, *flags, ROOT / "tests/scale.c", "-o", work / "scale"], ROOT)
            stage = work / "scale-test"
            stage.mkdir()
            print(run([work / "scale"], stage).stdout, end="")
    print("SFBuild V3 suite OK")
