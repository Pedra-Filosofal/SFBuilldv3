"""Run the Linux suite, collect gcov coverage and compare a versioned baseline."""

import argparse
import gzip
import hashlib
import json
import os
import re
import shlex
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
HEADER = ROOT / "dist/sf_build_v3.h"
BASELINE = ROOT / "tools/coverage-baseline.json"


def sources():
    # Validate source alignment. Lines outside the sections belong to the generator.
    mapping = {}
    lines = HEADER.read_text(encoding="utf-8").splitlines()
    for offset, text in enumerate(lines):
        match = re.fullmatch(r"/\* -+ (\w+) -+ \*/", text)
        if match:
            file = ROOT / "src" / (match[1] + ".inc")
            content = file.read_text(encoding="utf-8").rstrip().splitlines()
            if lines[offset + 1 : offset + 1 + len(content)] != content:
                raise ValueError(f"Section out of sync: {file.name}")
            for line in range(1, len(content) + 1):
                mapping[offset + 1 + line] = (file.name, line)
    if not mapping:
        raise ValueError("No source markers found")
    return mapping


def required_binaries(scale=False):
    names = {
        "driver",
        "sf",
        "build",
        "builder_cli",
        "hello-build",
        "library-build",
        "native-build",
    }
    names.update(path.stem for path in (ROOT / "tests/integration").glob("*.c"))
    if scale:
        names.add("scale")
    return names


def collect(folder, required):
    mapping = sources()
    modules = {}
    header_files = set()
    for report in sorted(folder.glob("*.gcov.json.gz")):
        with gzip.open(report, "rt", encoding="utf-8") as stream:
            entries = json.load(stream)["files"]
        for entry in entries:
            header = Path(entry["file"]).resolve()
            # cli_ux compiles a temporary copy of the same header in its starter
            # workspace. The copy is line-identical to the generated distribution.
            if header != HEADER.resolve() and header.name != HEADER.name:
                continue
            header_files.add(report.name.split(".gcov.json.gz")[0])
            for record in entry["lines"]:
                module, line = mapping[record["line_number"]]
                bucket = modules.setdefault(
                    module, {"lines": {}, "functions": {}, "branches": {}})
                bucket["lines"][line] = bucket["lines"].get(line, False) or record["count"] > 0
                for index, branch in enumerate(record.get("branches", [])):
                    key = (line, index)
                    bucket["branches"][key] = (
                        bucket["branches"].get(key, False) or branch["count"] > 0)
            for record in entry["functions"]:
                module, line = mapping[record["start_line"]]
                bucket = modules.setdefault(
                    module, {"lines": {}, "functions": {}, "branches": {}})
                key = (line, record["name"])
                bucket["functions"][key] = (
                    bucket["functions"].get(key, False) or record["execution_count"] > 0)
    if required - header_files:
        raise ValueError(f"Missing V3 coverage from {sorted(required - header_files)}")
    return modules


def covered_map(modules):
    result = {}
    for name in sorted(modules):
        module = modules[name]
        result[name] = {
            "lines": sorted(line for line, hit in module["lines"].items() if hit),
            "functions": sorted(f"{line}:{fn}" for (line, fn), hit in module["functions"].items()
                                if hit),
            "branches": sorted(f"{line}:{index}"
                               for (line, index), hit in module["branches"].items() if hit),
        }
    return result


def percent(hit, total):
    if not total:
        return "—"
    return f"{hit}/{total} ({100 * hit / total:.1f}%)"


def render(modules):
    rows = [
        "## SFBuild V3 · GCC / Linux",
        "",
        "| Módulo em src/ | Linhas | Funções | Ramos |",
        "|---|---:|---:|---:|",
    ]
    totals = [0] * 6
    for name, module in sorted(modules.items()):
        values = []
        for kind in ("lines", "functions", "branches"):
            counts = module[kind]
            values += [sum(bool(hit) for hit in counts.values()), len(counts)]
        totals = [a + b for a, b in zip(totals, values)]
        rows.append(
            f"| {name} | {percent(*values[0:2])} | {percent(*values[2:4])} | "
            f"{percent(*values[4:6])} |")
    rows += [
        f"| **Total** | **{percent(*totals[0:2])}** | **{percent(*totals[2:4])}** | "
        f"**{percent(*totals[4:6])}** |",
        "",
        "União das linhas, funções e ramos instrumentados do header, sem duplicar os executáveis.",
        "O resultado cobre os caminhos compilados em Linux. Cobertura de ramos vem do gcov.",
    ]
    return "\n".join(rows) + "\n"


def measure(root, rounds, scale):
    with tempfile.TemporaryDirectory(prefix="sf3-gcov-") as tmp:
        folder = Path(tmp).resolve()
        cc = ["gcc", "--coverage", "-fprofile-abs-path", "-dumpdir", str(folder) + os.sep]
        env = dict(os.environ, CC=shlex.join(cc))
        cmd = [sys.executable, "-u", "tests/run.py", "--rounds", str(rounds)]
        if scale:
            cmd += ["--scale"]
        subprocess.run(cmd, cwd=root, env=env, check=True)
        notes = sorted(folder.glob("*.gcno"))
        if not notes or any(not path.with_suffix(".gcda").is_file() for path in notes):
            raise RuntimeError("Incomplete GCC counter data")
        subprocess.run(
            ["gcov", "--json-format", "--branch-probabilities", *notes],
            cwd=folder,
            check=True,
            stdout=subprocess.DEVNULL,
        )
        return collect(folder, required_binaries(scale))


def gcc_version():
    return subprocess.check_output(["gcc", "--version"], text=True).splitlines()[0]


def payload(modules):
    return {
        "schema": 1,
        "header_sha256": hashlib.sha256(HEADER.read_bytes()).hexdigest(),
        "compiler": gcc_version(),
        "modules": covered_map(modules),
    }


def differences(current, baseline):
    problems = []
    for name in sorted(baseline):
        for kind in ("lines", "functions", "branches"):
            old = set(baseline[name].get(kind, []))
            now = set(current.get(name, {}).get(kind, []))
            missing = sorted(old - now)
            if missing:
                problems.append((name, kind, missing))
    return problems


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--rounds", type=int, default=20)
    parser.add_argument("--scale", action="store_true")
    parser.add_argument("--baseline", type=Path, default=BASELINE)
    parser.add_argument("--update-baseline", action="store_true",
                        help="write the measured covered map to --baseline")
    parser.add_argument("--write-map", type=Path,
                        help="also write the measured map (baseline format) to this path")
    parser.add_argument("--recheck", action="store_true",
                        help="run the suite twice and require identical covered maps")
    args = parser.parse_args()
    if not sys.platform.startswith("linux") or args.rounds < 1:
        parser.error("Requires Linux and a positive number of rounds")
    modules = measure(ROOT, args.rounds, args.scale)
    if args.recheck:
        second = measure(ROOT, args.rounds, args.scale)
        first_map, second_map = covered_map(modules), covered_map(second)
        if first_map != second_map:
            changed = [name for name in sorted(set(first_map) | set(second_map))
                       if first_map.get(name) != second_map.get(name)]
            raise SystemExit("Coverage map changed between identical runs: " + ", ".join(changed))
        print("Coverage determinism: two identical runs produced the same covered map")
    table = render(modules)
    print(table)
    if os.environ.get("GITHUB_STEP_SUMMARY"):
        with open(os.environ["GITHUB_STEP_SUMMARY"], "a", encoding="utf-8") as summary:
            summary.write(table)
    if args.write_map:
        args.write_map.parent.mkdir(parents=True, exist_ok=True)
        args.write_map.write_text(
            json.dumps(payload(modules), indent=2, sort_keys=True) + "\n", encoding="utf-8")
        print(f"Measured coverage map: {args.write_map}")
    if args.update_baseline:
        args.baseline.write_text(
            json.dumps(payload(modules), indent=2, sort_keys=True) + "\n", encoding="utf-8")
        print(f"Coverage baseline updated: {args.baseline}")
    else:
        if not args.baseline.exists():
            print(
                f"Coverage baseline is missing: {args.baseline}. Regression gating is inactive. "
                "Run on Linux with --update-baseline and commit the result.",
                file=sys.stderr,
            )
        else:
            baseline = json.loads(args.baseline.read_text(encoding="utf-8"))
            if baseline.get("schema") != 1:
                raise SystemExit("Unsupported coverage baseline schema")
            if baseline.get("header_sha256") != hashlib.sha256(HEADER.read_bytes()).hexdigest():
                print("Coverage baseline was recorded for a different header.")
            problems = differences(covered_map(modules), baseline.get("modules", {}))
            if problems:
                for name, kind, missing in problems:
                    print(f"Coverage regression in src/{name} ({kind}): {missing[:20]}",
                          file=sys.stderr)
                raise SystemExit(
                    "Covered items regressed against tools/coverage-baseline.json")
            print("Coverage baseline OK")
    for file, counters in sorted(modules.items()):
        missed = sorted(line for line, hit in counters["lines"].items() if not hit)
        if missed:
            print(f"src/{file} (linhas sem execução):", *missed)


if __name__ == "__main__":
    main()
