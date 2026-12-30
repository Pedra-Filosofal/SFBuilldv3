"""Demonstração local com GCC e duas cópias isoladas do exemplo hello."""
import json
import os
from pathlib import Path
import shutil
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[2]
HELLO = ROOT / "examples" / "hello"
# A receita hello observa todo o ambiente. Fornecemos o mesmo conjunto pequeno
# de variáveis para que PWD e outras diferenças da sessão não alterem a chave.
ENV = {"PATH": os.environ["PATH"], "CC": "gcc", "LC_ALL": "C"}


def build(work, cache, label, expected, readonly=False):
    cmd = [str(work.parent / "build"), "--stats", "--json",
           f"--shared-cache={cache}", "--cache-scope=hello-linux-gcc-demo"]
    if readonly:
        cmd.append("--cache-read-only")
    proc = subprocess.run(cmd, cwd=work, env=ENV, text=True, capture_output=True, timeout=60)
    if proc.returncode:
        raise SystemExit(proc.stderr)
    stats = json.loads(proc.stderr.splitlines()[-1])
    values = tuple(stats[k] for k in ("started", "shared_hits", "reused", "shared_stores"))
    print(f"{label:25} {values[0]:>8} {values[1]:>11} {values[2]:>8} {values[3]:>9}")
    if values != expected:
        raise SystemExit(f"Resultado inesperado em {label}. Esperado {expected}. Obtido {values}.")
    return subprocess.check_output([str(work / "app")], cwd=work, env=ENV, timeout=5).decode("utf-8")


def main():
    with tempfile.TemporaryDirectory(prefix="sf3-shared-") as tmp:
        base = Path(tmp).resolve()
        a, b, cache = base / "a", base / "b", base / "store"
        for dest in (a, b):
            shutil.copytree(HELLO / "src", dest / "src")
        subprocess.run(["gcc", "-std=c11", "-O2", "-I", str(ROOT / "dist"),
                        str(HELLO / "build.c"), "-o", str(base / "build")],
                       env=ENV, check=True, timeout=60)
        print("Build                     Inícios  Importadas   Locais   Gravadas")
        greeting = build(a, cache, "A com cache vazio", (3, 0, 0, 3))
        copied = build(b, cache, "B sem histórico", (0, 3, 0, 0), readonly=True)
        if greeting != copied or (a / "app").read_bytes() != (b / "app").read_bytes():
            raise SystemExit("Divergência entre os executáveis.")
        build(b, cache, "B sem mudanças", (0, 0, 3, 0), readonly=True)
        source = b / "src/greeting.c"
        original = source.read_text(encoding="utf-8")
        source.write_text(original.replace("V3!", "editada!"), encoding="utf-8")
        edited = build(b, cache, "B com uma edição", (2, 0, 1, 0), readonly=True)
        if greeting == edited:
            raise SystemExit("Alteração ignorada.")
        source.write_text(original, encoding="utf-8")
        reverted = build(b, cache, "B com edição revertida", (0, 2, 1, 0), readonly=True)
        if greeting != reverted:
            raise SystemExit("A reversão falhou.")
        print(reverted.strip())


if __name__ == "__main__":
    main()
