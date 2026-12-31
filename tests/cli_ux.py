"""Exercise the public starter workspace and its self-rebuilding driver."""
from hashlib import blake2b
import json
import os
from pathlib import Path
import shutil
import struct
import subprocess as sp
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[1]


def check(work, cc):
    compiler = cc[0]
    cl = compiler in ("cl", "clang-cl")
    suffix = ".exe" if os.name == "nt" else ""
    exe = None
    header = work / "sf_build_v3.h"
    recipe = work / "build.c"
    shutil.copy(ROOT / "dist/sf_build_v3.h", header)

    def compile_driver(src, name):
        nonlocal exe
        exe = work / (name + suffix)
        if cl:
            cmd = [*cc, "/nologo", "/std:c11", "/D_CRT_SECURE_NO_WARNINGS", "/I.", src,
                   "/Fe" + exe.name]
        else:
            cmd = [*cc, "-std=c11", "-Wall", "-Wextra", "-Werror", "-I.", src, "-o", exe.name]
        sp.run(cmd, cwd=work, check=True, timeout=120)

    def compile_into(directory, src, name):
        out = directory / (name + suffix)
        if cl:
            cmd = [*cc, "/nologo", "/std:c11", "/utf-8", "/D_CRT_SECURE_NO_WARNINGS", "/I",
                   str(directory), str(src), "/Fe" + str(out)]
        else:
            cmd = [*cc, "-std=c11", "-Wall", "-Wextra", "-Werror", "-I", str(directory),
                   str(src), "-o", str(out)]
        sp.run(cmd, cwd=directory, check=True, timeout=120)
        return out

    def run(*args, code=0, env=None):
        child_env = dict(os.environ, CC=compiler)
        if env:
            child_env.update(env)
        p = sp.run([exe, *args], cwd=work, env=child_env, text=True,
                   capture_output=True, timeout=90)
        assert p.returncode == code, (args, p.returncode, p.stdout, p.stderr)
        return p

    def stats(proc):
        events = [json.loads(line) for line in proc.stderr.splitlines()
                  if line.startswith('{"schema":3,')]
        assert events and events[-1]["event"] == "stats", (proc.stdout, proc.stderr)
        return events[-1]

    compile_driver(ROOT / "tools/sf.c", "bootstrap")
    run("init")
    starter = recipe.read_text()
    run("init", code=1)
    assert recipe.read_text() == starter
    assert run("init", "--jobs=2", code=2).stderr
    assert run("init", "--cache", code=2).stderr
    for option in ("--ssh=", "--ssh-config=", "--workspace="):
        error = run("build", "--worker=local,1", "--executor-id=dev", option, code=2)
        assert "expected a nonempty option value" in error.stderr, error.stderr
    assert run("why", "--help").stdout == run("help", "why").stdout
    assert "Try 'build'" in run("buid", code=2).stderr
    assert "SF_TESTS" in run("test", code=2).stderr
    if cl:
        driver = "SF_DRIVER_MSVC" if compiler == "cl" else "SF_DRIVER_CLANG_CL"
        starter = starter.replace(".recipe = {", ".toolchain.driver = " + driver +
                                  ', .recipe = {.driver = ' + driver +
                                  ', .flags = SF_ARGS("/D_CRT_SECURE_NO_WARNINGS"), ')
        recipe.write_text(starter)
    compile_driver(recipe.name, "build")
    report = run("doctor").stdout
    assert "Compiler" in report and "Linker" in report and "History" in report
    error = run("doctor", "--cc=missing-tool-123", "--json", code=1)
    hint = json.loads(error.stderr)["hint"]
    assert "PATH" in hint and "build doctor" not in hint
    assert "Try '--jobs'" in run("--jbos=private", code=2).stderr
    assert run("test", "--list").stdout.splitlines() == ["smoke"]
    assert "Try 'smoke'" in run("test", "smkoe", code=2).stderr
    assert "test --list" in run("test", "other", code=2).stderr
    assert not (work / ".sf-v3").exists()

    db = work / "compile_commands.json"
    db.write_text("owned by user")
    run("--compdb", code=1)
    assert db.read_text() == "owned by user"
    db.unlink()
    assert "[1/1] CC" in run("src/main.c", "--jobs", "2").stderr
    assert not (work / ("app" + suffix)).exists()
    built = run("test", "--compdb", "--verbose")
    assert "PASS smoke" in built.stderr and "Hello, SFBuild!" in built.stdout
    assert "[sf3] $" in built.stderr and "{out}" not in built.stderr
    data = json.loads(db.read_text())
    assert data == json.loads(run("compdb").stdout)
    assert data[0]["file"] == "src/main.c" and "{dep}" not in str(data)
    stamp = db.stat().st_mtime_ns
    run("--compdb", "--", "app")
    assert stamp == db.stat().st_mtime_ns
    assert run("why").stderr.strip() == "[sf3] Up to date | 2 reusable"
    assert "src/main.c" in run("why", "-v").stderr
    assert run("why", "app").stderr == run("why", "--", "app").stderr
    assert run("app").stderr.endswith("2 reused, 0 executed, 0 failed\n")
    assert "Hello, SFBuild!" in run("run", "app").stdout
    assert run("build", "app").stderr.endswith("2 reused, 0 executed, 0 failed\n")
    bad_epoch = run("build", "--json", env={"SOURCE_DATE_EPOCH": "not-a-number"}, code=1)
    bad_events = [json.loads(line) for line in bad_epoch.stderr.splitlines()
                  if line.startswith("{")]
    assert any("SOURCE_DATE_EPOCH" in json.dumps(event) for event in bad_events), bad_epoch.stderr
    state = work / ".sf-v3" / ("app.exe" if os.name == "nt" else "app")
    assert (state / "history.sf3").exists()

    def journal(paths):
        body = b"SF3I\x01\x00\x00\x00" + struct.pack("<I", len(paths))
        for path in sorted(paths):
            encoded = path.encode()
            body += struct.pack("<I", len(encoded)) + encoded
        return body + blake2b(body, digest_size=32).digest()

    inflight = state / "inflight.sf3"
    inflight.write_bytes(journal(["unowned/product"]))
    doctor = run("doctor").stdout
    assert "In-flight   1 products" in doctor and "clean blocked" in doctor, doctor
    inflight.write_bytes(b"SF3I\x01\x00\x00\x00broken")
    corrupt = run("doctor", code=1)
    assert "in-flight ownership journal" in corrupt.stderr, corrupt.stderr
    inflight.unlink()
    run("--compdb", "--profile=debug", "--", "app")
    assert data != json.loads(db.read_text())
    db.write_text("edited")
    run("--compdb", code=1)
    assert db.read_text() == "edited"

    old = exe.read_bytes()
    recipe.write_text("#error invalid recipe\n")
    assert "recipe refresh failed" in run("test", code=1).stderr
    assert exe.read_bytes() == old
    recipe.write_text(starter.replace('"smoke", SF_ARGS("{app}")',
                                      '"one", SF_ARGS("{app}")}, {"two", SF_ARGS("{app}")'))
    out = run("test", "--fast").stderr
    assert "RECIPE build.c" in out and "PASS two" in out and "[fast]" in out
    assert "RECIPE" not in run("test").stderr
    assert run("test", "--list").stdout.splitlines() == ["one", "two"]
    case = run("test", "two", "-k", "two").stderr
    assert "PASS one" not in case and "1 passed, 0 failed, 0 skipped" in case
    names = run("test", "--json", "--", "two", "one").stderr.splitlines()
    assert [e["name"] for e in map(json.loads, names) if e["event"] == "test"] == ["one", "two"]
    header_input = work / "src/answer.h"
    header_input.write_text("#define ANSWER 0\n")
    (work / "src/main.c").write_text('#include "answer.h"\nint main(void) {return ANSWER;}\n')
    run("app")
    header_input.write_text("#define ANSWER 1\n")
    why = run("why", "app").stderr
    assert "Header changed" in why and "src/answer.h" in why and "Waiting for src/main.c" in why, why
    assert "[discovery]" in run("why", "-v", "app").stderr
    (work / "src/main.c").write_text("int main(void) { return 7; }\n")
    assert "1 skipped" in run("test", code=7).stderr
    assert "2 failed" in run("test", "-k", code=7).stderr
    stamp = header.stat().st_mtime_ns
    header.write_bytes(header.read_bytes() + b"\n")
    os.utime(header, ns=(stamp, stamp))
    assert "RECIPE build.c" in run("build").stderr
    assert "RECIPE" not in run("build").stderr
    custom_cc = work / ("custom-cc" + suffix)
    custom_link = work / ("custom-link" + suffix)
    shutil.copy2(work / ("build" + suffix), custom_cc)
    shutil.copy2(work / ("build" + suffix), custom_link)

    compile_driver(ROOT / "tests/native_cli.c", "native_cli")
    assert run("--driver=msvc", "--profile=sanitize", code=2).stderr
    native_db = json.loads(run("compdb", "--driver=msvc").stdout)
    arguments = native_db[0]["arguments"]
    assert arguments[0] == "cl" and any(arg.startswith("/Fo") for arg in arguments)
    assert native_db[0]["output"].endswith(".obj")
    doctor = run("doctor", "--driver=gnu", f"--cc={custom_cc}",
                  f"--linker={custom_link}").stdout
    assert "custom-cc" in doctor and "custom-link" in doctor, doctor
    driver_name = "msvc" if compiler == "cl" else "clang-cl" if compiler == "clang-cl" else "gnu"
    options = [f"--cc={compiler}", f"--driver={driver_name}"]
    first = stats(run("--json", "--stats", "build", *options, "--toolchain-id=native-one"))
    assert first["started"] > 0, first
    again = stats(run("--json", "--stats", "build", *options, "--toolchain-id=native-one"))
    assert again["started"] == 0 and again["reused"] == first["started"], again
    changed = stats(run("--json", "--stats", "build", *options, "--toolchain-id=native-two"))
    assert changed["started"] > 0, changed
    print("CLI: starter, doctor, targets, tests, IDE database and driver refresh OK")

    compile_driver(ROOT / "tests/builder_cli.c", "builder_cli")
    for profile in ([], ["--profile=debug"]):
        error = run("undeclared", *profile, code=1).stderr
        assert "argv[2]" in error and "piece.txt" in error and "inputs" in error, error
    assert not (work / "primary.txt").exists() and not (work / "graph.debug.out").exists()
    (work / "piece.txt").write_text("stale")
    run("declared", "--profile=debug")
    assert (work / "graph.debug.out/result.txt").read_text() == "C"
    assert (work / "piece.txt").read_text() == "stale"
    (work / "piece.txt").unlink()
    run("declared")
    assert (work / "result.txt").read_text() == "C"
    for directory in ("lib/base", "include", "demo"):
        (work / directory).mkdir(parents=True)
    (work / "lib/base/base.c").write_text("int base(void) {return 21;}\n")
    (work / "include/base.h").write_text("int base(void);\n")
    (work / "lib/branch.c").write_text('#include "base.h"\nint FUNCTION(void) {return base();}\n')
    (work / "demo/main.c").write_text(
        "int first(void); int second(void);\nint main(void){return first()+second()!=42;}\n")
    (work / "other.c").write_text(
        '#include <string.h>\nint main(int n, char **v){return n!=2 || strcmp(v[1],"one argument");}\n')
    assert run("test", "--list").stdout.splitlines() == ["sum", "args"]
    assert run("targets", "-v").stderr.count("demo -> bin/demo") == 1
    assert "Archiver" in run("doctor").stdout
    run("run", code=2)
    run("run", "base", code=2)
    ambiguous = run("lib/branch.c", code=1).stderr
    assert all(s in ambiguous for s in ("multiple targets", "[first]", "[second]")), ambiguous
    assert "PASS args" in run("test", "args").stderr
    assert not (work / "bin" / ("demo" + suffix)).exists()
    run("run", "other", "--", "one argument")
    progress = run("run", "demo", "--jobs=3").stderr
    for target in ("first", "second"):
        assert f"CC   [{target}] lib/branch.c" in progress, progress
        assert f"AR   [{target}]" in progress, progress
    assert "LINK [demo]" in progress, progress
    verbose = run("why", "demo", "-v").stderr
    assert "[first] lib/branch.c" in verbose and "[second] lib/branch.c" in verbose, verbose
    assert "8 reused, 0 executed" in run("demo").stderr
    history = list(map(json.loads, run("provenance", "demo").stdout.splitlines()))
    assert {row["target"] for row in history} == {"base", "first", "second", "demo"}
    assert all("argv" not in row for row in history)
    (work / "include/base.h").write_text("int base(void); /* updated */\n")
    why = run("why", "demo").stderr
    for target in ("first", "second"):
        assert f"[{target}] lib/branch.c  Header changed" in why, why
        assert f"Waiting for [{target}] lib/branch.c" in why, why
    events = [json.loads(line) for line in run("why", "demo", "--json").stderr.splitlines()]
    assert {e["target"] for e in events if e.get("cause_path") == "include/base.h"} >= {
        "first", "second"}
    assert any(e.get("target") == "demo" and e.get("root_target") in ("first", "second")
               and e.get("producer_target") in ("first", "second") for e in events), events
    assert "2 passed" in run("test").stderr
    assert len(json.loads(run("compdb").stdout)) == 5
    assert "PASS sum" in run("test", "sum", "--profile=release").stderr
    assert "8 reused, 0 executed" in run("demo", "--profile=release").stderr
    run("clean", "--profile=release")
    assert (work / "bin" / ("demo" + suffix)).exists()
    assert run("--driver=msvc", "--profile=sanitize", code=2).stderr
    builder_db = json.loads(run("compdb", "--driver=msvc").stdout)
    assert builder_db
    assert all(entry["arguments"][0] == "cl" and entry["output"].endswith(".obj") and
               any(arg.startswith("/Fo") for arg in entry["arguments"])
               for entry in builder_db)
    doctor = run("doctor", f"--cc={custom_cc}", f"--linker={custom_link}").stdout
    assert "custom-cc" in doctor and "custom-link" in doctor, doctor
    builder_options = [f"--cc={compiler}", f"--driver={driver_name}"]
    first = stats(run("--json", "--stats", "demo", *builder_options,
                      "--toolchain-id=builder-one"))
    assert first["started"] > 0, first
    again = stats(run("--json", "--stats", "demo", *builder_options,
                      "--toolchain-id=builder-one"))
    assert again["started"] == 0 and again["reused"] == first["started"], again
    changed = stats(run("--json", "--stats", "demo", *builder_options,
                        "--toolchain-id=builder-two"))
    assert changed["started"] > 0, changed
    (work / "demo/main.c").unlink()
    (work / "demo").rmdir()
    run("clean")
    assert not (work / "bin" / ("demo" + suffix)).exists()
    print("Builder CLI: multiple executables, transitive archives, tests and profiles OK")


if __name__ == "__main__":
    with tempfile.TemporaryDirectory(prefix="sf3 ux ") as tmp:
        check(Path(tmp).resolve(), sys.argv[1:] or ["gcc"])
