"""Run the Linux suite and merge gcov hits for the exact generated SFBuild V3 header."""

import argparse
import gzip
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


def collect(folder):
    mapping = sources()
    modules = {}
    header_files = set()
    for report in sorted(folder.glob("*.gcov.json.gz")):
        with gzip.open(report, "rt", encoding="utf-8") as stream:
            entries = json.load(stream)["files"]
        for entry in entries:
            if Path(entry["file"]).resolve() != HEADER.resolve():
                continue
            header_files.add(report.name.split(".gcov.json.gz")[0])
            for kind, number, counter in (
                ("lines", "line_number", "count"),
                ("functions", "start_line", "execution_count"),
            ):
                for record in entry[kind]:
                    module, line = mapping[record[number]]
                    bucket = modules.setdefault(module, {"lines": {}, "functions": {}})[kind]
                    key = line if kind == "lines" else (line, record["name"])
                    bucket[key] = bucket.get(key, False) or record[counter] > 0
    required = {"driver", "build", *(p.stem for p in (ROOT / "tests/integration").glob("*.c"))}
    if required - header_files:
        raise ValueError(f"Missing V3 coverage from {sorted(required - header_files)}")
    return modules


def percent(hit, total):
    if not total:
        return "—"
    return f"{hit}/{total} ({100 * hit / total:.1f}%)"


def render(modules):
    rows = [
        "## SFBuild V3 · GCC / Linux",
        "",
        "| Módulo em src/ | Linhas | Funções |",
        "|---|---:|---:|",
    ]
    totals = [0, 0, 0, 0]
    for name, module in sorted(modules.items()):
        lines, functions = module["lines"], module["functions"]
        values = [sum(lines.values()), len(lines), sum(functions.values()), len(functions)]
        totals = [a + b for a, b in zip(totals, values)]
        rows.append(f"| {name} | {percent(*values[:2])} | {percent(*values[2:])} |")
    rows += [
        f"| **Total** | **{percent(*totals[:2])}** | **{percent(*totals[2:])}** |",
        "",
        "União das linhas e funções instrumentadas do header, sem duplicar os executáveis.",
        "O resultado cobre os caminhos compilados em Linux. A cobertura de ramos não é medida.",
    ]
    return "\n".join(rows) + "\n"


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--rounds", type=int, default=20)
    parser.add_argument("--scale", action="store_true")
    args = parser.parse_args()
    if not sys.platform.startswith("linux") or args.rounds < 1:
        parser.error("Requires Linux and a positive number of rounds")
    with tempfile.TemporaryDirectory(prefix="sf3-gcov-") as tmp:
        folder = Path(tmp).resolve()
        # Keep the counter files outside run.py's short-lived build directories.
        cc = ["gcc", "--coverage", "-fprofile-abs-path", "-dumpdir", str(folder) + "/"]
        env = dict(os.environ, CC=shlex.join(cc))
        cmd = [sys.executable, "-u", "tests/run.py", "--rounds", str(args.rounds)]
        if args.scale:
            cmd += ["--scale"]
        subprocess.run(cmd, cwd=ROOT, env=env, check=True)
        notes = sorted(folder.glob("*.gcno"))
        if not notes or any(not path.with_suffix(".gcda").is_file() for path in notes):
            raise RuntimeError("Incomplete GCC counter data")
        subprocess.run(
            ["gcov", "--json-format", *notes], cwd=folder, check=True, stdout=subprocess.DEVNULL
        )
        modules = collect(folder)
        table = render(modules)
        print(table)
        if os.environ.get("GITHUB_STEP_SUMMARY"):
            with open(os.environ["GITHUB_STEP_SUMMARY"], "a", encoding="utf-8") as summary:
                summary.write(table)
        for file, counters in sorted(modules.items()):
            missed = sorted(line for line, hit in counters["lines"].items() if not hit)
            if missed:
                print(f"src/{file} (linhas sem execução):", *missed)


if __name__ == "__main__":
    main()
