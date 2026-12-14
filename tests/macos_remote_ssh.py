#!/usr/bin/env python3
"""Independent macOS SSH adapter host + own localhost fixture; never user SSH state.

Requires existing clang, ssh-keygen and sshd. No App/SDK/model, installation,
user configuration edits or auto-approval. Output is retained, never cleaned here.
Use --source for a coordinated unpublished draft directory.
"""
import argparse
import base64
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
    parser.add_argument("--source", required=True, type=Path)
    parser.add_argument("--output", required=True, type=Path)
    parser.add_argument("--report", required=True, type=Path)
    options = parser.parse_args()
    account = pwd.getpwuid(os.getuid()).pw_name
    root = Path(__file__).resolve().parents[1]
    source = options.source.resolve()
    out = options.output.resolve()
    out.mkdir(parents=True, exist_ok=False)
    options.report.parent.mkdir(parents=True, exist_ok=True)
    records, results, private_keys, removed_keys = [], [], [], []

    def run(command, *, timeout=20, env=None, check=True):
        start = time.monotonic()
        proc = subprocess.run([str(x) for x in command], stdout=subprocess.PIPE,
                              stderr=subprocess.PIPE, timeout=timeout, env=env)
        record = {"command": [str(x) for x in command], "exit": proc.returncode,
                  "stdout": proc.stdout.decode("utf-8", "replace"),
                  "stderr": proc.stderr.decode("utf-8", "replace"),
                  "seconds": time.monotonic() - start}
        try:
            proc.stdout.decode("utf-8")
        except UnicodeDecodeError:
            record["stdoutBase64"] = base64.b64encode(proc.stdout).decode("ascii")
        if env:
            record["testEnvironment"] = {key: env[key] for key in ["DUNLIN_SSH_FAULT", "SSH_ASKPASS", "SSH_AUTH_SOCK"] if key in env}
        records.append(record)
        if check and proc.returncode:
            raise AssertionError(record)
        return record

    def expect(label, actual, wanted):
        passed = actual == wanted
        results.append({"case": label, "actual": actual, "expected": wanted, "pass": passed})
        if not passed:
            raise AssertionError(results[-1])

    def save():
        inputs = [source / "remote_ssh.c", source / "remote_ssh.h", Path(__file__),
                  root / "tests/macos_remote_ssh.c", root / "tests/macos_remote_ssh_faults.c", root / "include/dunlin/compact/tools.h",
                  root / "include/dunlin/compact/agent.h", Path("/usr/bin/ssh"), Path("/usr/sbin/sshd"),
                  Path("/opt/homebrew/opt/json-c/lib/libjson-c.a")]
        for name in ["host-key.pub", "client-key.pub", "known_hosts", "sshd_config", "sshd.log"]:
            inputs.extend(out.glob("fixture/" + name))
        binaries = list(out.glob("host*"))
        hashes = {str(p): hashlib.sha256(p.read_bytes()).hexdigest()
                  for p in inputs + binaries if p.is_file()}
        document = {"source": str(source), "platform": sys.platform, "uid": os.getuid(), "results": results,
                    "commands": records, "sha256": hashes,
                    "privateKeyCleanup": removed_keys,
                    "limits": ["Standalone host; not integrated App approval/durable admission evidence.",
                               "No universal remote process termination or all-descendant guarantee.",
                               "Fixture may be unavailable under macOS sshd platform restrictions.",
                               "System SSH/sshd and static JSON-C are not sanitizer-instrumented."]}
        options.report.write_text(json.dumps(document, indent=2) + "\n")

    server = None
    log = None
    try:
        run(["/usr/bin/uname", "-a"])
        run(["/usr/bin/ssh", "-V"])
        for suffix, flags in [("", []), ("-san", ["-fsanitize=address,undefined", "-fno-omit-frame-pointer"])]:
            run(["clang", "-std=c11", "-D_DARWIN_C_SOURCE", "-Wall", "-Wextra", "-Werror",
                 "-g", *flags, "-I" + str(root / "include"), "-I" + str(source),
                 "-I/opt/homebrew/opt/json-c/include", root / "tests/macos_remote_ssh.c",
                 source / "remote_ssh.c", "/opt/homebrew/opt/json-c/lib/libjson-c.a", "-o", out / ("host" + suffix)])
            substitutions = ["malloc", "strdup", "json_object_new_object", "json_object_new_string_len", "json_object_to_json_string_ext"]
            run(["clang", "-std=c11", "-D_DARWIN_C_SOURCE", "-Wall", "-Wextra", "-Werror", "-g", *flags,
                 *["-D" + x + "=dc_test_" + x for x in substitutions],
                 "-I" + str(root / "include"), "-I/opt/homebrew/opt/json-c/include",
                 "-c", source / "remote_ssh.c", "-o", out / ("fault" + suffix + ".o")])
            run(["clang", "-std=c11", "-D_DARWIN_C_SOURCE", "-Wall", "-Wextra", "-Werror", "-g", *flags,
                 "-I" + str(root / "include"), "-I" + str(source), "-I/opt/homebrew/opt/json-c/include",
                 root / "tests/macos_remote_ssh.c", root / "tests/macos_remote_ssh_faults.c", out / ("fault" + suffix + ".o"),
                 "/opt/homebrew/opt/json-c/lib/libjson-c.a", "-o", out / ("host-fault" + suffix)])

        def classify(label, tool, args, wanted, suffix=""):
            record = run([out / ("host" + suffix), "classify", tool, json.dumps(args)])
            expect(label + suffix, int(record["stdout"]), wanted)

        for suffix in ["", "-san"]:
            for command in ["ssh example.test mkdir -p /tmp/remote", "/usr/bin/ssh example.test apt update",
                            "ssh -p 2222 -l test -i /tmp/own-key -o UserKnownHostsFile=/tmp/known -oIdentitiesOnly=yes example.test true",
                            "ssh -- user@example.test 'printf remote; mkdir remote'", "ssh example.test printf '%s' literal"]:
                classify(command, "shell", {"command": command}, 1, suffix)
            classify("direct", "exec", {"executable": "ssh", "argv": ["host", "mkdir", "/tmp/remote"]}, 1, suffix)
            classify("exec-sh", "exec", {"executable": "/bin/sh", "argv": ["-c", "ssh host true"]}, 1, suffix)
            for command in ["echo ssh host true", "mkdir /tmp/local", "env ssh host true", "/tmp/ssh host true",
                            "python -c 'ssh host true'", "echo one\necho two", "echo one; echo two"]:
                classify(command, "shell", {"command": command}, 0, suffix)
            # These operators belong to the remote payload after the destination;
            # the adapter still spawns only /usr/bin/ssh, never a local shell.
            for command in ["ssh host true && mkdir /tmp/remote", "ssh host true; echo done", "ssh host true | cat",
                            "ssh host true >/tmp/output", "ssh host true 2>&1", "ssh host true &",
                            "ssh host ( true )", "ssh -oIdentitiesOnly=no host true"]:
                classify("remote literal " + command, "shell", {"command": command}, 1, suffix)
            for command in ["ssh host $(id)", "ssh host `id`", "ssh ; host true", "ssh -p 22 ; host true",
                            "ssh -o BatchMode=yes; host true", "ssh host", "ssh host ''", "ssh host -oProxyCommand=evil",
                            "ssh -p 0 host true", "ssh -p 65536 host true", "ssh -p +22 host true",
                            "ssh -p 22 -p 23 host true", "ssh -l a a@host true", "ssh -i relative host true",
                            "ssh -oUserKnownHostsFile=/tmp/%h host true", "ssh -i '/tmp/key with spaces' host true",
                            "ssh -oUserKnownHostsFile=/tmp/a -oUserKnownHostsFile=/tmp/b host true",
                            "ssh host true\n", "ssh host 'unfinished"]:
                classify(command, "shell", {"command": command}, -1, suffix)
            accepted = {"BatchMode": ["yes", "no"], "ConnectTimeout": ["1", "300"],
                        "ServerAliveInterval": ["1", "3600"], "ServerAliveCountMax": ["1", "10"],
                        "StrictHostKeyChecking": ["yes", "accept-new"], "PreferredAuthentications": ["publickey"],
                        "PasswordAuthentication": ["no"], "PubkeyAuthentication": ["yes", "no"],
                        "IdentitiesOnly": ["yes", "no"], "UserKnownHostsFile": ["/tmp/owned-known"]}
            rejected = {"ConnectTimeout": ["0", "301", "+1", "1x", "99999999999999999999"],
                        "ServerAliveInterval": ["0", "3601"], "ServerAliveCountMax": ["0", "11"],
                        "StrictHostKeyChecking": ["no", "ask"], "PreferredAuthentications": ["password", "publickey,password"],
                        "PasswordAuthentication": ["yes"], "BatchMode": ["YES", "", "yes-extra"],
                        "PubkeyAuthentication": ["maybe"], "IdentitiesOnly": ["maybe"]}
            for mapping, wanted in [(accepted, 1), (rejected, -1)]:
                for key, values in mapping.items():
                    for value in values:
                        for form in [["-o" + key + "=" + value], ["-o", key + "=" + value]]:
                            classify("option " + repr(form), "exec", {"executable": "ssh", "argv": form + ["host", "true"]}, wanted, suffix)
            for key in [*accepted, "ProxyCommand", "LocalCommand", "PermitLocalCommand", "KnownHostsCommand",
                        "IdentityAgent", "Match", "RemoteCommand"]:
                classify("no prefix match " + key, "exec", {"executable": "ssh", "argv": ["-o" + key + "Extra=yes", "host", "true"]}, -1, suffix)
            for command, reason in [("ssh -oProxyCommand=evil host true", "ProxyCommand"), ("ssh ; host true", "byte 4 (0x3b)")]:
                detail = json.loads(run([out / ("host" + suffix), "diagnose", "shell", json.dumps({"command": command})])["stdout"])
                expect("diagnostic rejected " + command + suffix, detail["match"], -1)
                expect("diagnostic detail " + command + suffix, reason in detail["reason"], True)
            def target(host, remote):
                body = {"executable": "ssh", "argv": ["-i/tmp/key", "-oUserKnownHostsFile=/tmp/known", host, remote]}
                return json.loads(run([out / ("host" + suffix), "diagnose", "exec", json.dumps(body)])["stdout"])["target"]
            expect("class ignores remote arguments" + suffix, target("user@HOST", "echo first"), target("user@host", "echo second"))
            expect("class distinguishes host" + suffix, target("one", "true") == target("two", "true"), False)
            for option in ["-F/tmp/config", "-Jproxy", "-L1234:host:80", "-R1234:host:80", "-D1234", "-A", "-X", "-Y",
                           "-f", "-t", "-T", "-N", "-S/tmp/control", "-Oexit", "-Wtarget:22", "-I/tmp/pkcs", "-E/tmp/log",
                           "-oProxyCommand=touch_marker", "-oLocalCommand=touch_marker", "-oPermitLocalCommand=yes",
                           "-oPKCS11Provider=/tmp/provider", "-oSecurityKeyProvider=/tmp/provider", "-oControlMaster=yes",
                           "-oControlPersist=yes", "-oForkAfterAuthentication=yes", "-oIdentityAgent=/tmp/agent",
                           "-oKnownHostsCommand=touch_marker", "-oMatch=exec", "-oRemoteCommand=touch_marker", "-oStrictHostKeyChecking=no"]:
                classify(option, "exec", {"executable": "ssh", "argv": [option, "host", "true"]}, -1, suffix)
            classify("embedded NUL", "exec", {"executable": "ssh", "argv": ["host\x00evil", "true"]}, -1, suffix)
            classify("wrong tagged argv", "exec", {"executable": "ssh", "argv": ["host", 3]}, -1, suffix)
            classify("too many argv", "exec", {"executable": "ssh", "argv": ["host"] + ["x"] * 65}, -1, suffix)
            classify("oversized SSH", "shell", {"command": "ssh host printf " + "x" * 16385}, -1, suffix)
            classify("oversized unrelated shell", "shell", {"command": "echo " + "x" * 16385}, 0, suffix)
            prefix = "ssh host printf "
            classify("exact request bytes", "shell", {"command": prefix + "x" * (16384 - len(prefix))}, 1, suffix)
            classify("escape ending at byte limit", "shell", {"command": prefix + "x" * (16382 - len(prefix)) + "\\a"}, 1, suffix)
            classify("escaped request overflow", "shell", {"command": prefix + "x" * (16383 - len(prefix)) + "\\aMORE"}, -1, suffix)
            classify("escape consuming beyond limit", "shell", {"command": prefix + "x" * (16383 - len(prefix)) + "\\a"}, -1, suffix)

        workspace = out / "workspace"
        workspace.mkdir()
        environment = dict(os.environ, SSH_ASKPASS=str(out / "must-not-execute"), SSH_AUTH_SOCK=str(out / "no-agent"))
        (out / "must-not-execute").write_text("#!/bin/sh\ntouch " + shlex.quote(str(out / "bad-askpass-effect")) + "\n")
        (out / "must-not-execute").chmod(0o700)

        def execute(label, args, wanted, *, tool="exec", cap=4096, timeout=3000, cancel=-1, suffix="", fault=None, cwd=None):
            env = dict(environment)
            if fault:
                env["DUNLIN_SSH_FAULT"] = fault
            record = run([out / ("host" + suffix), "execute", tool, json.dumps(args), cwd or workspace,
                          str(cap), str(timeout), str(cancel)], timeout=15, env=env)
            value = json.loads(record["stdout"])
            expect(label + suffix, value["status"], wanted)
            expect(label + " no approval" + suffix, value["approvals"], 0)
            expect(label + " descriptor ownership" + suffix, value["descriptor_delta"], 0)
            if wanted == 5 and value["result"] is not None:
                expect(label + " no replay" + suffix, value["result"]["noReplay"], True)
                expect(label + " unknown effects" + suffix, value["result"]["remoteEffectsConfirmed"], False)
                assert "inspect the remote state" in value["result"]["error"]
            if wanted == 14:
                expect(label + " known no effect" + suffix, value["result"]["effectApplied"], False)
                assert "-i /" in value["result"]["message"] and "UserKnownHostsFile=" in value["result"]["message"]
            return value

        for suffix in ["", "-san"]:
            execute("unsupported no spawn", {"executable": "ssh", "argv": ["-oLocalCommand=evil", "host", "true"]}, 3, suffix=suffix)
            execute("cancel before spawn", {"executable": "ssh", "argv": ["127.0.0.1", "true"]}, 2, cancel=0, suffix=suffix)
            execute("invalid timeout", {"executable": "ssh", "argv": ["127.0.0.1", "true"]}, 8, timeout=0, suffix=suffix)
            execute("invalid output cap", {"executable": "ssh", "argv": ["127.0.0.1", "true"]}, 8, cap=0, suffix=suffix)
            references = ["-i", str(out / "nonexistent-owned-key"), "-oUserKnownHostsFile=" + str(out / "nonexistent-owned-known")]
            execute("missing explicit references", {"executable": "ssh", "argv": ["127.0.0.1", "true"]}, 14, suffix=suffix)
            execute("invalid cwd", {"executable": "ssh", "argv": references + ["127.0.0.1", "true"]}, 1, cwd=out / "missing-cwd", suffix=suffix)
            with socket.socket() as reserved:
                reserved.bind(("127.0.0.1", 0))
                port = reserved.getsockname()[1]
                execute("exit255 closed port", {"executable": "ssh", "argv": ["-p", str(port)] + references + ["127.0.0.1", "true"]}, 5, suffix=suffix)

        # Own ephemeral keys only; no global/user SSH state is read or modified.
        fixture = out / "fixture"
        fixture.mkdir(mode=0o700)
        private_keys = [fixture / "host-key", fixture / "client-key"]
        run(["/usr/bin/ssh-keygen", "-q", "-t", "ed25519", "-N", "", "-f", fixture / "host-key"])
        run(["/usr/bin/ssh-keygen", "-q", "-t", "ed25519", "-N", "", "-f", fixture / "client-key"])
        with socket.socket() as sock:
            sock.bind(("127.0.0.1", 0))
            port = sock.getsockname()[1]
        config = fixture / "sshd_config"
        config.write_text("\n".join([
            "ListenAddress 127.0.0.1", "Port " + str(port), "HostKey " + str(fixture / "host-key"),
            "PidFile " + str(fixture / "sshd.pid"), "AuthorizedKeysFile " + str(fixture / "client-key.pub"),
            "StrictModes no", "UsePAM no", "PasswordAuthentication no", "KbdInteractiveAuthentication no",
            "PubkeyAuthentication yes", "AllowUsers " + account, "PermitUserEnvironment no",
            "AllowTcpForwarding no", "AllowAgentForwarding no", "X11Forwarding no", "PermitTunnel no",
            "LogLevel VERBOSE", "Subsystem sftp internal-sftp", ""]))
        (fixture / "known_hosts").write_text("[127.0.0.1]:" + str(port) + " " + (fixture / "host-key.pub").read_text())
        log = (fixture / "sshd.log").open("wb")
        server_command = ["/usr/sbin/sshd", "-D", "-e", "-f", str(config)]
        server = subprocess.Popen(server_command, stdin=subprocess.DEVNULL, stdout=log, stderr=subprocess.STDOUT)
        records.append({"command": server_command, "owned_pid": server.pid, "log": str(fixture / "sshd.log")})
        listening = False
        for _ in range(100):
            if server.poll() is not None:
                break
            try:
                with socket.create_connection(("127.0.0.1", port), timeout=0.1):
                    listening = True
                    break
            except OSError:
                time.sleep(0.02)
        if not listening:
            raise RuntimeError("own sshd unavailable; inspect " + str(fixture / "sshd.log"))
        server_uid = run(["/bin/ps", "-o", "uid=", "-p", str(server.pid)])
        expect("actual nonroot fixture uid", int(server_uid["stdout"]), os.getuid())
        base = ["-p", str(port), "-l", account, "-i", str(fixture / "client-key"),
                "-oUserKnownHostsFile=" + str(fixture / "known_hosts"), "127.0.0.1"]
        for suffix in ["", "-san"]:
            for tool in ["exec", "shell", "exec-sh"]:
                remote = base + ["printf SSH_RECEIPT; printf SSH_STDERR >&2"]
                if tool == "shell":
                    args = {"command": shlex.join(["ssh", *remote])}
                elif tool == "exec-sh":
                    args = {"executable": "/bin/sh", "argv": ["-c", shlex.join(["ssh", *remote])]}
                else:
                    args = {"executable": "/usr/bin/ssh", "argv": remote}
                value = execute("actual " + tool, args, 0, tool="shell" if tool == "shell" else "exec", suffix=suffix)
                expect("stdout receipt " + tool + suffix, value["result"]["output"], "SSH_RECEIPTSSH_STDERR")
                expect("pinned cwd " + tool + suffix, value["result"]["cwd"], str(workspace))
                expect("exit receipt " + tool + suffix, value["result"]["exit_code"], 0)
            execute("known remote failure", {"executable": "ssh", "argv": base + ["exit 7"]}, 9, suffix=suffix)
            execute("remote255 ambiguous", {"executable": "ssh", "argv": base + ["exit 255"]}, 5, suffix=suffix)
            execute("bounded lost output", {"executable": "ssh", "argv": base + ["printf 123456789"]}, 5, cap=8, suffix=suffix)
            execute("exact output bound", {"executable": "ssh", "argv": base + ["printf 12345678"]}, 0, cap=8, suffix=suffix)
            execute("invalid UTF-8 receipt", {"executable": "ssh", "argv": base + ["printf '\\377'"]}, 5, suffix=suffix)
            value = execute("valid UTF-8 receipt", {"executable": "ssh", "argv": base + ["printf '\\303\\251'"]}, 0, cap=2, suffix=suffix)
            expect("UTF-8 preserved" + suffix, value["result"]["output"], "é")
            value = execute("NUL output receipt", {"executable": "ssh", "argv": base + ["printf '\\000'"]}, 0, cap=1, suffix=suffix)
            expect("NUL preserved" + suffix, value["result"]["output"], "\x00")
            execute("postspawn deadline", {"executable": "ssh", "argv": base + ["sleep 1"]}, 5, timeout=150, suffix=suffix)
            execute("postspawn cancellation", {"executable": "ssh", "argv": base + ["sleep 1"]}, 5, cancel=150, suffix=suffix)
            no_known = base.copy()
            no_known.remove("-oUserKnownHostsFile=" + str(fixture / "known_hosts"))
            execute("no implicit host trust", {"executable": "ssh", "argv": no_known + ["true"]}, 14, suffix=suffix)
            no_identity = base.copy()
            identity_index = no_identity.index("-i")
            del no_identity[identity_index:identity_index + 2]
            execute("no implicit identity", {"executable": "ssh", "argv": no_identity + ["true"]}, 14, suffix=suffix)
            value = execute("stdin null", {"executable": "ssh", "argv": base + ["read value || printf NULL_STDIN"]}, 0, suffix=suffix)
            expect("remote stdin null" + suffix, value["result"]["output"], "NULL_STDIN")
            effect_dir = fixture / ("remote-effect" + suffix)
            effect_file = effect_dir / "created-over-ssh"
            effect = "mkdir -p " + shlex.quote(str(effect_dir)) + "; printf ACTUAL_SSH >" + shlex.quote(str(effect_file))
            execute("actual approved remote mkdir", {"executable": "ssh", "argv": base + [effect]}, 0, suffix=suffix)
            expect("actual remote effect" + suffix, effect_file.read_text(), "ACTUAL_SSH")
            for kind in ["deadline", "cancel"]:
                counter = fixture / ("unknown-once-" + kind + suffix)
                command = "printf 'ONCE\\n' >>" + shlex.quote(str(counter)) + "; sleep 1"
                execute("unknown effect " + kind, {"executable": "ssh", "argv": base + [command]}, 5,
                        timeout=150 if kind == "deadline" else 3000, cancel=150 if kind == "cancel" else -1, suffix=suffix)
                expect("no adapter replay " + kind + suffix, counter.read_text(), "ONCE\n")
            for mode in ["malloc1", "malloc2"]:
                execute("pre-spawn allocation " + mode, {"executable": "ssh", "argv": base + ["true"]}, 1,
                        suffix="-fault" + suffix, fault=mode)
            classify_host = run([out / ("host-fault" + suffix), "classify", "shell", json.dumps({"command": "ssh host true"})],
                                env=dict(environment, DUNLIN_SSH_FAULT="malloc1"))
            expect("classifier OOM fail closed" + suffix, int(classify_host["stdout"]), -1)
            for mode in ["strdup", "jsonobject", "stringlen", "serialize"]:
                counter = fixture / ("postspawn-" + mode + suffix)
                effect = "printf 'ONCE\\n' >>" + shlex.quote(str(counter))
                value = execute("postspawn receipt allocation " + mode, {"executable": "ssh", "argv": base + [effect]}, 5,
                                suffix="-fault" + suffix, fault=mode)
                expect("failed receipt remains null " + mode + suffix, value["result"], None)
                expect("receipt failure no replay " + mode + suffix, counter.read_text(), "ONCE\n")
            value = execute("denied serialization failure", {"executable": "ssh", "argv": ["-oLocalCommand=evil", "host", "true"]}, 3,
                            suffix="-fault" + suffix, fault="serialize")
            expect("denied allocation stable" + suffix, value["result"], None)
        expect("askpass never invoked", (out / "bad-askpass-effect").exists(), False)
        # Remote sleepers are own, bounded one-second fixtures. Allow natural exit;
        # never claim killing SSH proves remote effects or descendants stopped.
        time.sleep(1.1)
        save()
        print(json.dumps({"pass": True, "checks": len(results), "report": str(options.report)}))
        return 0
    except Exception as exc:
        results.append({"case": "runner", "pass": False, "error": repr(exc)})
        save()
        print(repr(exc), file=sys.stderr)
        return 1
    finally:
        if server is not None:
            if server.poll() is None:
                server.terminate()  # only the Popen-created server, never process groups
            try:
                server.wait(timeout=5)
            except subprocess.TimeoutExpired:
                server.kill()
                server.wait(timeout=5)
            records.append({"owned_server_exit": server.returncode})
        if log is not None:
            log.close()
        for path in private_keys:
            if path.is_file() and not path.is_symlink():
                removed_keys.append({"path": str(path), "sha256": hashlib.sha256(path.read_bytes()).hexdigest(),
                                     "bytes": path.stat().st_size, "removed": True})
                path.unlink()
        save()


if __name__ == "__main__":
    raise SystemExit(main())
