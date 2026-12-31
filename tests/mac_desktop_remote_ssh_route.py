#!/usr/bin/env python3
"""Actual C approved route + loopback SSH, deterministic proposal/approval fixture.

No App, real model/provider, Docker, installs or user SSH configuration/keys.
Existing static dependencies supply unchanged Loop/session/platform services.
Positive bundle authentication is an injected host fact; real native approval
and App Sandbox network/signature acceptance remain parent-owned.
"""
import argparse
import hashlib
import json
import os
from pathlib import Path
import pwd
import shlex
import socket
import subprocess
import sys
import time


def main():
    parser = argparse.ArgumentParser(__doc__)
    parser.add_argument("--output", required=True, type=Path)
    parser.add_argument("--report", required=True, type=Path)
    args = parser.parse_args()
    root = Path(__file__).resolve().parents[1]
    out = args.output.resolve()
    assert "new-integration" in str(out) and (root / "build") in out.parents
    out.mkdir(parents=True, exist_ok=False)
    args.report.parent.mkdir(parents=True, exist_ok=True)
    commands, results, deleted = [], [], []
    private = []
    server, log = None, None
    source_names = ["desktop/remote_ssh.c", "desktop/remote_ssh.h", "desktop/workspace_commands.c",
                    "desktop/project_files.c", "dunlin-compact/platform/tools.c",
                    "tests/mac_desktop_remote_ssh_route.c", "tests/mac_desktop_remote_ssh_route.py"]
    initial_hashes = {p: hashlib.sha256((root / p).read_bytes()).hexdigest() for p in source_names}
    libraries = [root / p for p in [
        "build/desktop/xcode-Debug/libdunlin-desktop.a", "build/desktop/xcode-Debug/libdunlin.a",
        "build/desktop/xcode-Debug/libdunlin-kernel.a", "build/native-deps/macos26/lib/libjson-c.a",
        "build/native-deps/media-current/lib/libcurl.a", "build/native-deps/macos26/lib/libssl.a",
        "build/native-deps/macos26/lib/libcrypto.a"]]

    def save():
        artifact_paths = libraries + [p for p in out.rglob("*") if p.is_file() and p not in private]
        document = {"uid": os.getuid(), "commands": commands, "results": results,
                    "sourceSHA256": initial_hashes, "privateKeyCleanup": deleted,
                    "artifactSHA256": {str(p): hashlib.sha256(p.read_bytes()).hexdigest() for p in artifact_paths},
                    "limits": ["Deterministic C proposal/approval and positive bundle-resolver fixtures; not native/model/manual approval.",
                               "Actual Loop pending snapshot, project/core approved seam, SSH and nonroot loopback sshd.",
                               "本机执行器使用路由桩，未运行本机命令。",
                               "Static Loop/session/dependencies and system SSH/sshd are not sanitizer-instrumented."]}
        args.report.write_text(json.dumps(document, indent=2) + "\n")

    def run(argv, timeout=20):
        p = subprocess.run([str(x) for x in argv], stdout=subprocess.PIPE, stderr=subprocess.PIPE, timeout=timeout)
        record = {"command": [str(x) for x in argv], "exit": p.returncode,
                  "stdout": p.stdout.decode("utf-8", "replace"), "stderr": p.stderr.decode("utf-8", "replace")}
        commands.append(record)
        if p.returncode:
            raise AssertionError(record)
        return record

    def check(label, actual, expected):
        record = {"case": label, "actual": actual, "expected": expected, "pass": actual == expected}
        results.append(record)
        if not record["pass"]:
            raise AssertionError(record)

    try:
        run(["clang", "--version"])
        run(["/usr/bin/ssh", "-V"])
        for suffix, flags in [("", []), ("-san", ["-fsanitize=address,undefined", "-fno-omit-frame-pointer"])]:
            command = ["clang", "-std=c11", "-D_DARWIN_C_SOURCE", "-Wall", "-Wextra", "-Werror", "-g", *flags,
                       "-I" + str(root / "include"), "-I" + str(root / "desktop"),
                       "-I" + str(root / "build/native-deps/macos26/include"),
                       root / "tests/mac_desktop_remote_ssh_route.c", root / "desktop/remote_ssh.c",
                       root / "desktop/project_files.c", root / "dunlin-compact/platform/tools.c", *libraries]
            for framework in ["Foundation", "LocalAuthentication", "Security", "CoreFoundation", "SystemConfiguration",
                              "CoreServices", "ImageIO", "CoreGraphics"]:
                command += ["-framework", framework]
            command += ["-lsqlite3", "-lxml2", "-liconv", "-lz", "-ledit", "-o", out / ("host" + suffix)]
            run(command, timeout=60)
        fixture = out / "fixture"
        fixture.mkdir(mode=0o700)
        private = [fixture / "host-key", fixture / "client-key"]
        for key in private:
            run(["/usr/bin/ssh-keygen", "-q", "-t", "ed25519", "-N", "", "-f", key])
        with socket.socket() as sock:
            sock.bind(("127.0.0.1", 0))
            port = sock.getsockname()[1]
        account = pwd.getpwuid(os.getuid()).pw_name
        config = fixture / "sshd_config"
        config.write_text("\n".join([
            "ListenAddress 127.0.0.1", "Port " + str(port), "HostKey " + str(private[0]),
            "PidFile " + str(fixture / "sshd.pid"), "AuthorizedKeysFile " + str(private[1]) + ".pub",
            "StrictModes no", "UsePAM no", "PasswordAuthentication no", "KbdInteractiveAuthentication no",
            "PubkeyAuthentication yes", "AllowUsers " + account, "PermitUserEnvironment no",
            "AllowTcpForwarding no", "AllowAgentForwarding no", "X11Forwarding no", "PermitTunnel no", "LogLevel VERBOSE", ""]))
        known = fixture / "known_hosts"
        known.write_text("[127.0.0.1]:" + str(port) + " " + private[0].with_suffix(".pub").read_text())
        log = (fixture / "sshd.log").open("wb")
        command = ["/usr/sbin/sshd", "-D", "-e", "-f", str(config)]
        server = subprocess.Popen(command, stdin=subprocess.DEVNULL, stdout=log, stderr=subprocess.STDOUT)
        commands.append({"command": command, "owned_pid": server.pid})
        for _ in range(100):
            if server.poll() is not None:
                raise RuntimeError("own sshd exited: " + str(fixture / "sshd.log"))
            try:
                with socket.create_connection(("127.0.0.1", port), timeout=0.1):
                    break
            except OSError:
                time.sleep(0.02)
        else:
            raise RuntimeError("own loopback sshd unavailable")
        check("own nonroot sshd", int(run(["/bin/ps", "-o", "uid=", "-p", str(server.pid)])["stdout"]), os.getuid())
        base = ["-p", str(port), "-l", account, "-i", str(private[1]), "-oUserKnownHostsFile=" + str(known), "127.0.0.1"]
        case_count = 0

        def route(label, remote, *, suffix="", mode="normal", policy="ask", form="exec", timeout=2000, cancel=-1):
            nonlocal case_count
            case_count += 1
            directory = out / ("case-%03d" % case_count)
            directory.mkdir(mode=0o700)
            if form == "shell":
                tool, body = "shell", {"command": shlex.join(["/usr/bin/ssh", *remote])}
            elif form == "exec-sh":
                tool, body = "exec", {"executable": "/bin/sh", "argv": ["-c", shlex.join(["/usr/bin/ssh", *remote])]}
            elif form == "literal":
                tool, body = "shell", {"command": remote}
            else:
                tool, body = "exec", {"executable": "/usr/bin/ssh", "argv": remote}
            r = run([out / ("host" + suffix), directory, mode, policy, tool, json.dumps(body), str(timeout), str(cancel)], timeout=20)
            value = json.loads(r["stdout"])
            results.append({"case": label + suffix, "observation": value, "pass": True})
            return value

        for suffix in ["", "-san"]:
            for form in ["exec", "shell", "exec-sh"]:
                marker = fixture / ("actual-" + form + suffix)
                command = "mkdir -p " + shlex.quote(str(marker)) + "; printf ROUTED >" + shlex.quote(str(marker / "receipt"))
                value = route("actual approved route " + form, base + [command], suffix=suffix, form=form)
                check("actual effect " + form + suffix, (marker / "receipt").read_text(), "ROUTED")
                for key, expected in [("status", 0), ("transport", 0), ("approvals", 1), ("dispatches", 1), ("ssh", 1), ("local", 0)]:
                    check(form + " " + key + suffix, value[key], expected)
            for mode in ["deny", "save-fail", "pre-cancel", "unauth", "auth-real", "classifier-failure"]:
                marker = fixture / ("must-not-exist-" + mode + suffix)
                value = route(mode, base + ["printf BAD >" + shlex.quote(str(marker))], suffix=suffix, mode=mode)
                check(mode + " no SSH" + suffix, value["ssh"], 0)
                check(mode + " no fallback" + suffix, value["local"], 0)
                check(mode + " no effect" + suffix, marker.exists(), False)
                if mode in ["unauth", "auth-real", "classifier-failure"]:
                    check(mode + " denied by route" + suffix, value["dispatchStatus"], 3)
                if mode in ["unauth", "auth-real"]:
                    check(mode + " original detail and exact Settings guide" + suffix, value["denialText"],
                          "Local project command helper failed code signature validation. 请在设置中检查本机命令组件。若应用刚更新或重建，请重新打开应用")
            value = route("unsupported recognized", ["-oProxyCommand=forbidden", *base, "true"], suffix=suffix)
            check("unsupported no SSH" + suffix, value["ssh"], 0)
            check("unsupported no fallback" + suffix, value["local"], 0)
            check("unsupported denied by route" + suffix, value["dispatchStatus"], 3)
            check("option diagnostic" + suffix, "ProxyCommand" in value["denialText"], True)
            for tail in ["; printf REMOTE_TAIL", " >" + shlex.quote(str(fixture / ("remote-redirection" + suffix)))]:
                command = shlex.join(["/usr/bin/ssh", *base, "printf REMOTE_HEAD"]) + tail
                value = route("remote literal operators", command, suffix=suffix, form="literal")
                check("remote operators dispatched" + suffix, value["dispatchStatus"], 0)
                check("remote operators SSH" + suffix, value["ssh"], 1)
                check("remote operators no fallback" + suffix, value["local"], 0)
            check("remote redirection actual effect" + suffix, (fixture / ("remote-redirection" + suffix)).read_text(), "REMOTE_HEAD")
            value = route("local prefix operator rejected", "ssh ; " + shlex.join(base + ["true"]), suffix=suffix, form="literal")
            check("local prefix denied" + suffix, value["dispatchStatus"], 3)
            check("local prefix diagnostic" + suffix, "byte 4 (0x3b)" in value["denialText"], True)
            check("local prefix no fallback" + suffix, value["local"], 0)
            for option in ["identity", "known", "both"]:
                missing = base.copy()
                if option in ["identity", "both"]:
                    at = missing.index("-i")
                    del missing[at:at+2]
                if option in ["known", "both"]:
                    missing.remove("-oUserKnownHostsFile=" + str(known))
                value = route("preflight " + option, missing + ["true"], suffix=suffix)
                for key in ["approvals", "dispatches", "pendingSaves", "ssh", "local"]:
                    check("preflight " + key + " " + option + suffix, value[key], 0)
                check("preflight no pending " + option + suffix, value["pending"], False)
                assert value["admission"] != 0
                assert "-i /" in value["admissionReason"] and "UserKnownHostsFile=" in value["admissionReason"]
            for policy in ["readOnly", "noTools"]:
                value = route(policy, base + ["true"], suffix=suffix, policy=policy)
                check(policy + " no approval" + suffix, value["approvals"], 0)
                check(policy + " no dispatch" + suffix, value["dispatches"], 0)
            value = route("none", base + ["true"], suffix=suffix, mode="none")
            check("none no dispatch" + suffix, value["dispatches"], 0)
            value = route("readonly alias", "pwd", suffix=suffix, form="literal")
            check("readonly no dispatch" + suffix, value["dispatches"], 0)
            value = route("local unchanged", "touch fixture-local.txt", suffix=suffix, form="literal")
            check("local route" + suffix, value["local"], 1)
            check("local no SSH" + suffix, value["ssh"], 0)
            value = route("missing executor", base + ["true"], suffix=suffix, mode="missing")
            check("missing executor denied" + suffix, value["dispatchStatus"], 3)
            check("no local dispatch" + suffix, value["local"], 0)
            check("missing no SSH" + suffix, value["ssh"], 0)
            check("missing not resolved locally" + suffix, value["resolutions"], 0)
            for code in [7, 255]:
                value = route("remote exit " + str(code), base + ["exit " + str(code)], suffix=suffix)
                check("known vs unknown exit " + str(code) + suffix, value["transport"], 9 if code == 7 else 5)
                if code == 255:
                    check("exit255 no replay" + suffix, value["noReplay"], True)
                    check("exit255 pending retained" + suffix, value["pending"], True)
            for mode in ["timeout", "cancel"]:
                marker = fixture / ("unknown-once-" + mode + suffix)
                command = "printf 'ONCE\\n' >>" + shlex.quote(str(marker)) + "; sleep 1"
                value = route(mode, base + [command], suffix=suffix, timeout=200 if mode == "timeout" else 2000,
                              cancel=200 if mode == "cancel" else -1)
                check(mode + " transport unknown" + suffix, value["transport"], 5)
                check(mode + " no replay" + suffix, value["noReplay"], True)
                check(mode + " once effect" + suffix, marker.read_text(), "ONCE\n")
        time.sleep(1.1)  # only our one-second fixture commands finish naturally
        for p, sha in initial_hashes.items():
            check("source unchanged " + p, hashlib.sha256((root / p).read_bytes()).hexdigest(), sha)
        print(json.dumps({"pass": True, "cases": case_count, "checks": len(results), "report": str(args.report)}))
        return 0
    except Exception as exc:
        results.append({"case": "runner", "pass": False, "error": repr(exc)})
        print(repr(exc), file=sys.stderr)
        return 1
    finally:
        if server is not None:
            if server.poll() is None:
                server.terminate()
            try:
                server.wait(timeout=5)
            except subprocess.TimeoutExpired:
                server.kill()
                server.wait(timeout=5)
            commands.append({"owned_server_exit": server.returncode})
        if log is not None:
            log.close()
        # Delete generated private material before any optional registry cleanup
        # can fail. Only safe hashes/public references enter retained evidence.
        for p in private:
            if p.is_file() and not p.is_symlink():
                deleted.append({"path": str(p), "sha256": hashlib.sha256(p.read_bytes()).hexdigest(), "bytes": p.stat().st_size})
                p.unlink()
        host = out / "host"
        cleanup_error = None
        try:
            if host.exists():
                for workspace in sorted(out.glob("case-*/workspace")):
                    # Only this test's own roots; no shared-registry sweep.
                    run([host, "cleanup-registration", workspace])
        except Exception as exc:
            cleanup_error = exc
            results.append({"case": "own registration cleanup", "pass": False, "error": repr(exc)})
        save()
        if cleanup_error is not None:
            raise cleanup_error


if __name__ == "__main__":
    raise SystemExit(main())
