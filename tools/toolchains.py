"""Prepare a local Lean/CBMC environment for Windows x64 or Ubuntu 24.04 x64."""
import argparse
import hashlib
import os
from pathlib import Path
import platform
import shutil
import subprocess as sp
import sys
import tempfile
import zipfile

ROOT = Path(__file__).resolve().parents[1]
TOOLS = Path(os.environ.get("SFBUILD_TOOLS", ROOT / "toolchains")).resolve()
CACHE = ROOT / ".downloads"
WINDOWS = os.name == "nt"
LEAN = "4.37.1"
CBMC = "6.11.0"
LEAN_DIR = TOOLS / f"lean-{LEAN}-{'windows' if WINDOWS else 'linux'}"
CBMC_DIR = TOOLS / f"cbmc-{CBMC}"
CBMC_PREFIX = CBMC_DIR if WINDOWS else CBMC_DIR / "usr"
DIGESTS = {
    f"lean-{LEAN}-windows.zip": "9d68c16e1b2c98cc7ffd6540ffaa1c4bc58cb0690263a7d7c892fe9d329df463",
    f"lean-{LEAN}-linux.tar.zst": "dd354d8f12414de3ca9c53290c70c38f4272bd6d6c9b659da24fd3438873bea1",
    f"cbmc-{CBMC}-win64.msi": "8dcb29c2e91329898ecde5b79198dad2f4b5ebc5cb6b7d15e892c4fe26c6ea53",
    f"ubuntu-24.04-cbmc-{CBMC}-Linux.deb": "b3721aa541038384d7801ea3aeabbcddc3e8845ac8f1cbff637cf8dec7481ac8",
}


def download(release, name):
    CACHE.mkdir(exist_ok=True)
    archive = CACHE / name
    path = archive if archive.is_file() else CACHE / (name + ".part")
    if path != archive:
        url = f"https://github.com/{release}/{name}"
        print(f"Downloading {name}", flush=True)
        sp.run(["curl", "-fL", "--retry", "3", "-o", path, url], check=True)
    digest = hashlib.sha256()
    with path.open("rb") as stream:
        for chunk in iter(lambda: stream.read(1024 * 1024), b""):
            digest.update(chunk)
    if digest.hexdigest() != DIGESTS[name]:
        sys.exit(f"SHA-256 mismatch for {path}. Discard the file and retry.")
    if path != archive:
        path.replace(archive)
    return archive


def install():
    if platform.machine().lower() not in ("amd64", "x86_64") or sys.platform not in ("win32", "linux"):
        sys.exit("Portable setup supports Windows x64 and Ubuntu 24.04 x64. Use --check with PATH.")
    TOOLS.mkdir(parents=True, exist_ok=True)
    # Extract outside the final paths so a failed setup cannot hide a partial install.
    with tempfile.TemporaryDirectory(dir=TOOLS) as tmp:
        work = Path(tmp)
        if not CBMC_DIR.exists():
            name = f"cbmc-{CBMC}-win64.msi" if WINDOWS else f"ubuntu-24.04-cbmc-{CBMC}-Linux.deb"
            archive = download(f"diffblue/cbmc/releases/download/cbmc-{CBMC}", name)
            dest = work / "cbmc"
            if WINDOWS:
                # Administrative extraction only. No system-wide installation.
                # MSI quotes the property value only, including in paths with spaces.
                sp.run(f'msiexec.exe /a "{archive}" /qn TARGETDIR="{dest}"',
                       check=True, timeout=120)
                binary, = dest.rglob("bin/cbmc.exe")
                dest = binary.parents[1]
            else:
                sp.run(["dpkg-deb", "-x", archive, dest], check=True)
            dest.rename(CBMC_DIR)
        if not LEAN_DIR.exists():
            name = LEAN_DIR.name + (".zip" if WINDOWS else ".tar.zst")
            archive = download(f"leanprover/lean4/releases/download/v{LEAN}", name)
            if WINDOWS:
                with zipfile.ZipFile(archive) as z:
                    z.extractall(work)
            else:
                sp.run(["tar", "--zstd", "-xf", archive, "-C", work], check=True)
            (work / LEAN_DIR.name).rename(LEAN_DIR)


def activate():
    """Use local tools first and allow an existing PATH installation."""
    paths = [str(d / "bin") for d in (LEAN_DIR, CBMC_PREFIX) if (d / "bin").is_dir()]
    os.environ["PATH"] = os.pathsep.join([*paths, os.environ["PATH"]])
    lib = CBMC_PREFIX / "lib/x86_64-linux-gnu"
    if not WINDOWS and lib.is_dir():
        os.environ["LD_LIBRARY_PATH"] = os.pathsep.join(filter(None, [str(lib), os.getenv("LD_LIBRARY_PATH")]))
    for command, prefix in (("lean", f"Lean (version {LEAN},"), ("lake", f"Lean version {LEAN})"),
                            ("cbmc", CBMC + " "), ("gcc", "")):
        if not shutil.which(command):
            sys.exit(f"Missing {command}. Install GCC and run python tools/toolchains.py.")
        version = sp.check_output([command, "--version"], text=True).splitlines()[0]
        if prefix not in version:
            sys.exit(f"Unexpected {command} version: {version}")
        print(version, flush=True)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--check", action="store_true", help="Test existing tools without downloading")
    args = parser.parse_args()
    if not args.check:
        install()
    activate()
    smoke = ROOT / "tests/smoke"
    sp.run(["lean", smoke / "LeanSmoke.lean"], check=True)
    sp.run(["cbmc", "--gcc", smoke / "cbmc_smoke.c"], check=True)
