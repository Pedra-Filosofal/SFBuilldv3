"""Equivalent C workloads. All generation, configuration and checks are outside the clocks."""
from pathlib import Path
import json
import os
import random
import shutil
import time

from support import EXE, WIN, compile_c, invoke, save, summary

TOOLS = ("sf", "sf-reference", "sf-fast", "sf-cache", "sf-shared", "ninja", "make", "cmake-ninja", "cmake-make")
CASES = ("clean", "noop", "source", "header", "missing")
FLAGS = "-std=c11 -O0"


def find_tools(names):
    commands = {"ninja": ["ninja", "ninja-build"], "make": ["mingw32-make", "make"] if WIN
                else ["gmake", "make"], "cmake": ["cmake"]}
    required = {item for name in names if name in TOOLS and not name.startswith("sf")
                for item in name.split("-")}
    tools = {}
    for name in sorted(required):
        path = next((shutil.which(c) for c in commands[name] if shutil.which(c)), None)
        if not path:
            raise ValueError(f"{name} unavailable. Select installed backends with --tools.")
        tools[name] = str(Path(path).absolute())
    return tools


def source(i, bonus=0):
    return f'#include "common.h"\nint f{i}(void){{return {i}+VALUE+{bonus};}}\n'


def project(d, units):
    src = d / "src"
    src.mkdir(parents=True)
    (src / "common.h").write_text("#define VALUE 10\n")
    main = ["#include <stdio.h>"]
    for i in range(units):
        (src / f"u{i:05}.c").write_text(source(i))
        main.append(f"int f{i}(void);")
    main.append("int main(void){")
    main += [f'printf("%d\\n",f{i}());' for i in range(units)]
    main.append("return 0;}")
    (src / "main.c").write_text("\n".join(main) + "\n")
    return sorted(p.relative_to(d).as_posix() for p in src.glob("*.c"))


def edit(path, text, app):
    # Ensure a strictly newer mtime for Make/Ninja, including on coarse filesystems.
    stamp = int(app.stat().st_mtime)
    end = time.monotonic() + 4
    path.write_text(text)
    while int(path.stat().st_mtime) <= stamp:
        if time.monotonic() > end:
            raise RuntimeError("filesystem timestamp did not advance")
        time.sleep(0.025)
        path.touch()


def configure(name, d, sources, binaries, tools, args, env):
    cc = Path(args.cc).as_posix()
    j = str(args.jobs)
    target = "app" + EXE
    if name.startswith("sf"):
        extra = {"sf-fast": ["--fast"], "sf-cache": ["--cache"],
                 "sf-shared": [f"--shared-cache={(d.parent / (d.name + '-store')).as_posix()}",
                               "--cache-scope=bench-v1"]}.get(name, [])
        return [binaries.get(name, binaries["sf"]), "-q", "-j", j, *extra], d / target, None
    if name.startswith("cmake-"):
        backend = name.split("-")[1]
        generator = "Ninja" if backend == "ninja" else ("MinGW Makefiles" if WIN else "Unix Makefiles")
        (d / "CMakeLists.txt").write_text(
            "cmake_minimum_required(VERSION 3.16)\nproject(sample C)\n"
            "add_executable(app " + " ".join(sources) + ")\n")
        cmake = tools["cmake"]
        _, ms = invoke([cmake, "-S", ".", "-B", "build", "-G", generator,
                        f"-DCMAKE_MAKE_PROGRAM={Path(tools[backend]).as_posix()}",
                        "-DCMAKE_C_COMPILER=" + cc, "-DCMAKE_BUILD_TYPE=", "-DCMAKE_C_FLAGS=" + FLAGS],
                       d, env)
        return [cmake, "--build", "build", "--parallel", j], d / "build" / target, ms
    objects = [Path(s).stem + ".o" for s in sources]
    objs = " ".join(objects)
    if name == "make":
        (d / "Makefile").write_text(
            f'{target}: {objs}\n\t"{cc}" $^ -o $@\n'
            f'%.o: src/%.c\n\t"{cc}" {FLAGS} -MD -MF $@.d -MT $@ -c $< -o $@\n'
            '-include ' + " ".join(o + ".d" for o in objects) + "\n")
        return [tools["make"], "-s", "-j", j], d / target, None
    (d / "build.ninja").write_text(
        f'rule cc\n  command = "{cc}" {FLAGS} -MD -MF $out.d -MT $out -c $in -o $out\n'
        '  depfile = $out.d\n  deps = gcc\n'
        f'rule link\n  command = "{cc}" $in -o $out\n'
        + "".join(f"build {o}: cc {s}\n" for o, s in zip(objects, sources))
        + f"build {target}: link {objs}\ndefault {target}\n")
    return [tools["ninja"], "--quiet", "-j", j], d / target, None


def validate(d, app, env, units, case):
    proc, _ = invoke([app], d, env)
    changed = case in ("header", "missing")
    expected = [str(i + (20 if changed else 10) + (7 if i == 0 and case not in ("clean", "noop") else 0))
                for i in range(units)]
    if proc.stdout.decode("ascii").splitlines() != expected:
        raise ValueError(f"{d.name} delivered a wrong result in {case}")


def one(name, d, binaries, tools, args, env):
    files = project(d, args.units)
    command, app, setup = configure(name, d, files, binaries, tools, args, env)
    times = {} if setup is None else {"configure": setup}
    for case in CASES:
        if case == "source":
            edit(d / "src/u00000.c", source(0, 7), app)
        elif case == "header":
            edit(d / "src/common.h", "#define VALUE 20\n", app)
        elif case == "missing":
            app.unlink()
        _, times[case] = invoke(command, d, env, timeout=600)
        validate(d, app, env, args.units, case)
    if name in ("sf-cache", "sf-shared"):
        # Confirm in a separate run that a missing executable really hits this cache.
        app.unlink()
        proc, _ = invoke([*command, "--json", "--stats"], d, env)
        stats = json.loads(proc.stderr.splitlines()[-1])
        if stats["started"] or stats["restored"] != 1 or stats["shared_hits"] != int(name == "sf-shared"):
            raise ValueError(f"unexpected recovery in {name}: {stats}")
        validate(d, app, env, args.units, "missing")
    if name == "sf-shared" and args.extra:
        other = d.with_name(d.name + "-consumer")
        shutil.copytree(d / "src", other / "src")
        proc, times["import"] = invoke([*command, "--cache-read-only", "--json", "--stats"], other, env)
        stats = json.loads(proc.stderr.splitlines()[-1])
        if stats["started"] or stats["shared_hits"] != len(files) + 1:
            raise ValueError(f"incomplete cross-workspace import: {stats}")
        validate(other, other / app.name, env, args.units, "missing")
    if name == "sf" and args.extra:
        for mode in ("plan", "certify", "check-certificate", "verify"):
            extra = ["--", "proof.sf3c"] if "certif" in mode else []
            _, times[mode] = invoke([*command, mode, *extra], d, env, timeout=600)
            validate(d, app, env, args.units, "missing")
    return times


def compare(args, work, meta, profiles=None):
    names = list(args.tools)
    tools = find_tools(names)
    versions = {k: invoke([v, "--version"], work)[0].stdout.decode(errors="replace").splitlines()[0]
                for k, v in tools.items()}
    env = dict(os.environ, CC=args.cc, SOURCE_DATE_EPOCH="946684800")
    for var in ("MAKEFLAGS", "MFLAGS", "CFLAGS", "CPPFLAGS", "LDFLAGS", "CMAKE_GENERATOR",
                "SF_TEST_OUTPUT", "SF_TEST_FLAG", "WITH_LIB"):
        env.pop(var, None)
    binaries, setup, pairs = {}, {}, {}

    def driver(name, defines, expected):
        binaries[name] = work / (name + EXE)
        setup[name] = compile_c(args.cc, "bench/project.c", binaries[name], defines)
        proc, _ = invoke([binaries[name], "--bench-masks"], work)
        pair = tuple(map(int, proc.stdout.strip().split(b",")))
        if pair != expected:
            raise ValueError(f"{name} expected {expected}, got {pair}")
        pairs[name] = pair

    if profiles:
        for name in ("sf", "sf-reference"):
            if name not in names:
                names.append(name)
    if any(name.startswith("sf") for name in names):
        driver("sf", [], (7, 3))
    if "sf-reference" in names:
        driver("sf-reference", ["-DSF_BUILD_OPT_PROFILE=SF_BUILD_OPT_BASELINE"], (0, 0))
    if profiles:
        from masks import flags, MASKS
        distinct = {pair: name for name, pair in pairs.items()}
        for profile in ("balanced", "memory", "velocity"):
            pair = tuple(map(int, profiles[profile]["mask"].split(",")))
            if pair not in MASKS:
                raise ValueError("invalid profile mask")
            name = "sf-" + profile
            if pair not in distinct:
                distinct[pair] = name
                driver(name, flags(pair), pair)
                names.append(name)
            print(f"{name} -> {distinct[pair]} {pair}")
    for name in names:
        if name.startswith("sf") and name not in pairs:
            pairs[name] = pairs["sf"]
    data = {name: {} for name in names}
    rng = random.Random(args.seed)
    for run in range(args.repeat):
        order = names.copy()
        rng.shuffle(order)
        for name in order:
            d = work / f"{name}-{run}"
            values = one(name, d, binaries, tools, args, env)
            for case, ms in values.items():
                data[name].setdefault(case, []).append(ms)
            print(f"{run+1}/{args.repeat} {name:15} " +
                  " ".join(f"{k}={ms:.1f}" for k, ms in values.items()), flush=True)
    rows = {name: {case: summary(series) for case, series in cases.items()}
            for name, cases in data.items()}
    save(args.out / "compare.json", dict(meta=meta, tools=versions, flags=FLAGS,
                                        driver_compile_ms=setup, masks=pairs, profiles=profiles, wall_ms=rows))
    print("\nMedian wall time (ms)")
    columns = list(dict.fromkeys(k for row in rows.values() for k in row))
    print("tool".ljust(17), *[k.rjust(10) for k in columns])
    for name, row in rows.items():
        print(name.ljust(17), *[(f"{row[k]['median']:.2f}" if k in row else "-").rjust(max(10, len(k)))
                                for k in columns])
