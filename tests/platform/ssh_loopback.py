"""Launch private OpenSSH on loopback with temporary host and client keys."""

from pathlib import Path
import os, socket, subprocess as sp, getpass, shutil, tempfile, time, sys
from contextlib import contextmanager


@contextmanager
def local_ssh():
    with tempfile.TemporaryDirectory(prefix="sf-loop-") as here:
        d = Path(here)
        for name in ("user", "server"):
            sp.run(["ssh-keygen", "-q", "-t", "ed25519", "-N", "", "-f", d / name], check=True)
        with socket.socket() as sock:
            sock.bind(("127.0.0.1", 0))
            port = sock.getsockname()[1]
        (d / "daemon").write_text(f"""ListenAddress 127.0.0.1
Port {port}
HostKey {d}/server
PidFile {d}/daemon.pid
AuthorizedKeysFile {d}/user.pub
AuthenticationMethods publickey
PasswordAuthentication no
KbdInteractiveAuthentication no
UsePAM no
AllowUsers {getpass.getuser()}
DisableForwarding yes
PermitTTY no
""")
        (d / "known_hosts").write_text(f"[127.0.0.1]:{port} " + (d / "server.pub").read_text())
        (d / "client").write_text(f"""Host worker-a worker-b
    Hostname 127.0.0.1
    Port {port}
    User {getpass.getuser()}
    UserKnownHostsFile {d}/known_hosts
    StrictHostKeyChecking yes
    IdentitiesOnly yes
    IdentityAgent none
    IdentityFile {d}/user
    BatchMode yes
    LogLevel ERROR
""")
        proc = sp.Popen(
            [shutil.which("sshd") or "/usr/sbin/sshd", "-D", "-e", "-f", d / "daemon"],
            stderr=sp.PIPE,
        )
        try:
            for _ in range(100):
                if proc.poll() is not None:
                    raise RuntimeError(proc.stderr.read().decode())
                try:
                    with socket.create_connection(("127.0.0.1", port), timeout=1):
                        break
                except OSError:
                    time.sleep(0.03)
            sp.run(["ssh", "-F", d / "client", "worker-a", "true"], check=True, timeout=8)
            yield d / "client"
        except Exception:
            if proc.poll() is None:
                proc.terminate()
            print(proc.communicate(timeout=5)[1].decode(), file=sys.stderr)
            raise
        finally:
            if proc.poll() is None:
                proc.terminate()
            proc.wait(timeout=5)


def exercise(config, work):
    import json

    root = Path(__file__).resolve().parents[2]
    exe = work / "build"
    sp.run(
        [
            "gcc",
            "-std=c11",
            "-Wall",
            "-Wextra",
            "-Werror",
            "-O1",
            "-I",
            root / "dist",
            root / "tests/driver.c",
            "-o",
            exe,
        ],
        check=True,
    )
    d = work / "worker's project"
    (d / "src").mkdir(parents=True)
    (d / "src/main.c").write_text("int f(void); int main(void){return f();}\n")
    (d / "src/f.c").write_text("int f(void){return 17;}\n")
    mount = work / "different mount"
    mount.symlink_to(d, target_is_directory=True)
    env = {**os.environ, "CC": "gcc"}
    workers = [
        "--worker=worker-a,1",
        "--worker=worker-b,1",
        "--executor-id=loopback",
        "--ssh-config=" + str(config),
    ]

    def invoke(*opts, code=0):
        r = sp.run([exe, *opts], cwd=d, capture_output=True, text=True, env=env, timeout=30)
        assert r.returncode == code, (opts, r.stderr)
        return r

    def stats(*opts, code=0):
        r = invoke("--stats", "--json", *opts, code=code)
        events = [
            json.loads(line) for line in r.stderr.splitlines() if line.startswith('{"schema":3')
        ]
        return events[-1], [e["detail"] for e in events if e["event"] == "dispatch"]

    assert stats("plan", *workers)[0]["pending"] == 3 and not (d / ".sf-v3").exists()
    report, dispatch = stats("distributed", *workers)
    assert report["remote_dispatches"] == 3 and dispatch == ["worker-a", "worker-b", "worker-a"]
    assert sp.run([d / "app"], cwd=d).returncode == 17
    report, dispatch = stats(*workers, "--ssh=./offline")
    assert report["reused"] == 3 and not dispatch
    offline = [*workers, "--ssh=./offline"]
    records = [json.loads(s) for s in invoke("provenance", *offline).stdout.splitlines()]
    assert all(r["origin"] == "ssh" and r["predicted_current"] for r in records)
    assert {r["worker"] for r in records} == {"worker-a", "worker-b"}
    invoke("certify", *offline, "--", "remote.sf3c")
    invoke("check-certificate", *offline, "--", "remote.sf3c")
    print("OpenSSH loopback: recorded worker attribution and offline certification OK")
    assert stats("verify", *workers)[0]["remote_dispatches"] == 6
    report, dispatch = stats(
        "rebuild", *workers, "--worker=local,1", "--workspace=" + str(mount), "-j1"
    )
    assert report["remote_dispatches"] == 2 and report["local_dispatches"] == 1
    assert dispatch == ["worker-a", "worker-b", "local"]
    print(
        "OpenSSH loopback: two host aliases, plan, build, offline reuse, verify, mixed slots and alternate mount OK"
    )
    guard = d / ".sf-v3/app/pending"
    assert not list(guard.iterdir())
    prior = (d / ".sf-v3/app/history.sf3").read_bytes()
    # A deliberate cd failure exits the wrapper before the command can start.
    report, _ = stats(
        "rebuild", *workers, "--workspace=" + str(work / "does-not-exist"), "-j1", code=1
    )
    assert report["commits"] == 0 and report["remote_uncertain"] == 1
    assert (d / ".sf-v3/app/history.sf3").read_bytes() == prior
    (ticket,) = list(guard.iterdir())
    invoke("clean", code=1)
    invoke("recover", code=3)
    invoke("recover", "--confirm-stopped=" + str(ticket.relative_to(d)))
    assert not list(guard.iterdir())
    assert stats(*workers, "--workspace=" + str(mount))[0]["reused"] == 3
    print(
        "OpenSSH loopback: failed mount, preserved history, fenced clean and confirmed recovery OK"
    )


if __name__ == "__main__":
    if not __debug__:
        sys.exit("Run without python -O")
    with local_ssh() as config, tempfile.TemporaryDirectory(prefix="sf-ssh-test-") as work:
        exercise(config, Path(work))
