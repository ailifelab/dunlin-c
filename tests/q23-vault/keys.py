"""仅对新建且带合成槽的独立宿主输入预设凭据及单次维护选择。"""
import fcntl
import json
import os
from pathlib import Path
import pty
import select
import subprocess
import tempfile
import termios
import time

from probes import Trial, command, guard

route = "http://127.0.0.1:39721/v1"
ofm = "ofm-"+"a"*32


def foreground_terminal():
    # 迁移必须在子进程的前台控制终端确认，不可通过管道代答。
    os.setsid()
    fcntl.ioctl(0, termios.TIOCSCTTY, 0)


class Keys(Trial):
    def __init__(self, base):
        super().__init__(base, "key")

    def tty(self, action, target, *args, value=None, code=0, vault="", stale=False, effects=None, revision=None):
        before = self.registry()
        rev = before["revision"] if revision is None else revision
        assert action in ("provider-connect", "provider-key", "model-key", "provider-import-ofm",
                          "provider-key-delete", "model-key-delete", "provider-key-migrate", "model-key-migrate")
        cmd = [command, *self.base_args, "--revision", str(rev), action, target, *map(str, args)]
        migrating = action.endswith("-migrate")
        master, slave = pty.openpty()
        old = termios.tcgetattr(slave)
        i = len(self.events())
        try:
            with subprocess.Popen(cmd, stdin=slave, stdout=subprocess.PIPE, stderr=slave, cwd=self.base,
                                  env=dict(self.env, Q23_VAULT=vault),
                                  preexec_fn=foreground_terminal if migrating else None) as p:
                screen = b""
                try:
                    prompt = b"hidden, Enter to save" if isinstance(value, int) else b"[y/N]"
                    if migrating:
                        prompt = b"Type migrate to confirm"
                    stop = time.monotonic()+6
                    if value is not None:
                        while prompt not in screen:
                            assert p.poll() is None and time.monotonic() < stop, (action, p.poll(), len(screen))
                            if select.select([master], [], [], .1)[0]:
                                screen += os.read(master, 4096)
                        assert route.encode() in screen
                        if isinstance(value, int):
                            assert not termios.tcgetattr(slave)[3] & termios.ECHO
                            line = "synthetic-private-"+str(value)
                        else:
                            assert value in ("yes", "no")
                            line = "migrate" if migrating and value == "yes" else value
                        if stale:
                            updated = self.save(before)
                            assert updated["revision"] == rev+1
                        os.write(master, line.encode()+b"\n")
                    if migrating:
                        # 关闭父进程持有的从端，同时排空终端和标准输出，避免退出时互等。
                        assert termios.tcgetattr(slave) == old
                        os.close(slave)
                        slave = -1
                        raw = b""
                        stop = time.monotonic()+8
                        pending = {master, p.stdout.fileno()}
                        while pending:
                            assert time.monotonic() < stop
                            for fd in select.select(list(pending), [], [], .1)[0]:
                                part = os.read(fd, 4096)
                                if not part:
                                    pending.remove(fd)
                                elif fd == master:
                                    screen += part
                                else:
                                    raw += part
                        os.close(master)
                        master = -1
                        p.wait(timeout=3)
                    else:
                        raw = p.communicate(timeout=8)[0]
                        while select.select([master], [], [], 0)[0]:
                            screen += os.read(master, 4096)
                        assert termios.tcgetattr(slave) == old
                    guard(raw)
                    assert b"synthetic-private-" not in screen and ofm.encode() not in screen
                    actual = self.events()[i:]
                    print(action, target, "revision", rev, "exit", p.returncode, "vault", vault or "ok", "events", actual or "-")
                    assert p.returncode == code and len(raw.splitlines()) == 1, (action, code, p.returncode)
                    reply = json.loads(raw)
                    if value is None:
                        assert prompt not in screen and not actual
                    if code:
                        assert reply["status"] == "error"
                    else:
                        assert reply["id"] == target and reply["identity"] == "local"
                        if action.endswith(("-migrate", "-delete")):
                            assert reply["migrated" if action.endswith("migrate") else "deleted"] and reply["revision"] == rev
                        else:
                            assert reply["stored"] and reply["revision"] == rev+1
                    if effects is not None:
                        assert actual == effects, (actual, effects)
                finally:
                    if migrating and master >= 0:
                        os.close(master)
                        master = -1
                    if p.poll() is None:
                        p.terminate()
        finally:
            if master >= 0: os.close(master)
            if slave >= 0: os.close(slave)

    def check(self, target, code=0, vault=""):
        self.target = target
        answer = self.probe("check", code=code, vault=vault, effects="")
        if not code:
            assert answer["credential"] == "available"

    def provider(self):
        self.tty("provider-connect", "p", "Test", "chat", route, value=1)
        self.gui("load", "p", 1)
        self.plain("model-add", "p", "linked", "wire", "name", "256", flags=self.base_args+["--revision", "1"])
        before = self.registry()
        first = self.shared/before["providers"][0]["credentialID"]
        assert first.read_text() == "0"
        self.tty("provider-key", "p", code=69, revision=1)
        self.tty("model-key", "linked", code=1)
        self.tty("provider-key", "p", value=2, code=1, vault="write-failed")
        self.gui("fail-save", "p", 2, vault="write-failed")
        self.gui("retarget", "p", 2, effects="")
        assert self.registry() == before and list(self.shared.iterdir()) == [first]
        self.tty("provider-key", "p", value=2)
        current = self.registry()
        p, = current["providers"]
        m, = current["models"]
        assert p["credentialRevision"] == m["credentialRevision"] == 2
        assert not first.exists() and p["credentialID"] == m["credentialID"]
        self.gui("load", "linked", 2)
        self.gui("save", "p", 3)
        current = self.registry()
        p, = current["providers"]
        m, = current["models"]
        assert p["credentialRevision"] == m["credentialRevision"] == 3
        assert p["credentialID"] == m["credentialID"] and (self.shared/p["credentialID"]).read_text() == "2"
        self.check("p")
        self.check("p", code=1, vault="locked")
        self.check("p", code=1, vault="no-group")
        self.tty("provider-key-delete", "p", value="no", code=1, effects="")
        self.tty("provider-key-delete", "p", value="yes", code=69, stale=True, effects="")
        self.gui("load", "p", 3)
        self.tty("provider-key-delete", "p", value="yes")
        self.check("p", code=1)
        self.gui("absent", "linked", 3)
        assert self.registry()["models"] == current["models"]
        print("PASS CLI creation and rotation, Swift edit and linked model propagation, stale/declined delete then explicit deletion")

    def migrate(self):
        cfg = self.registry()
        entry = dict(endpoint=route, protocolName="chat", authentication="bearer", credentialRevision=1)
        p_ref, m_ref = "ck"+"d"*32, "ck"+"e"*32
        cfg["providers"] = [dict(entry, id="p", name="sample", credentialID=p_ref)]
        cfg["models"] = [dict(entry, id="solo", name="independent", model="wire", maxOutput=256, credentialID=m_ref)]
        self.save(cfg)
        before = self.registry()
        for name, target, ref in (("provider", "p", p_ref), ("model", "solo", m_ref)):
            action = name+"-key-migrate"
            old, new = self.legacy/ref, self.shared/ref
            self.tty(action, target, value="yes", code=1)
            old.write_text("0")
            self.tty(action, target, value="no", code=1, effects="")
            self.tty(action, target, value="yes", code=1, vault="deny")
            self.gui("deny-migration", target, 1, vault="deny")
            assert not new.exists() and old.read_text() == "0"
            new.write_text("2")
            self.tty(action, target, value="yes", code=1)
            assert new.read_text() == "2" and old.read_text() == "0"
            new.unlink()
            self.tty(action, target, value="yes")
            self.tty(action, target, value="yes")
            assert old.read_text() == new.read_text() == "0"
            self.gui("load", target, 1)
            self.tty(name+"-key-delete", target, value="yes", vault="deny", code=1)
            assert old.exists() and new.exists()
            self.tty(name+"-key-delete", target, value="yes")
            assert not old.exists() and not new.exists()
            old.write_text("1")
            self.gui("migrate", target, 2)
            assert old.read_text() == new.read_text() == "1"
            if name == "provider":
                self.check(target)
            self.gui("remove", target, 2)
            assert not old.exists() and not new.exists() and self.registry() == before
            print("PASS", name, "legacy import consent, collisions, idempotence, double deletion and Swift to CLI handoff")
        self.tty("model-key", "solo", value=3)
        self.gui("load", "solo", 3)
        model, = self.registry()["models"]
        assert model["credentialRevision"] == 2 and self.registry()["providers"] == before["providers"]
        print("PASS independent model-key preserves provider")

    def local_file(self):
        f = self.base/"settings.json"
        settings = dict(forwardKey=ofm, enabled=True, standalonePort=39721)
        f.write_text(json.dumps(settings))
        f.chmod(0o644)
        self.tty("provider-import-ofm", "local", f, code=1)
        self.gui("refuse-file", "local", 4)
        f.chmod(0o600)
        self.tty("provider-import-ofm", "local", f, "https://example.invalid/v1", code=1)
        self.gui("refuse-address", "local", 4)
        f.write_text(json.dumps(dict(settings, enabled=False)))
        self.tty("provider-import-ofm", "local", f, code=1)
        self.gui("refuse-file", "local", 4)
        f.write_text(json.dumps(settings))
        self.tty("provider-import-ofm", "local", f, value="no", code=1, effects="")
        assert not list(self.shared.iterdir()) and self.registry()["revision"] == 0
        self.tty("provider-import-ofm", "local", f, value="yes")
        self.gui("load", "local", 4)
        p, = self.registry()["providers"]
        assert p["endpoint"] == route and p["authentication"] == "bearer" and p["retryPolicy"] == "normal"
        self.check("local")
        print("PASS OFM CLI import read by Swift, file mode, disabled, remote address and decline")

    def swift_file(self):
        f = self.base/"settings.json"
        f.write_text(json.dumps(dict(forwardKey=ofm, enabled=True, standalonePort=39721)))
        self.gui("ofm", "swlocal", 4)
        self.check("swlocal")
        p, = self.registry()["providers"]
        assert p["endpoint"] == route and p["authentication"] == "bearer"
        assert p["retryPolicy"]["mode"] == "normal"
        print("PASS Swift editor import persisted, CLI resolves generated reference")


if __name__ == "__main__":
    for name in os.environ.get("Q23_KEYS", "provider migrate local_file swift_file").split():
        assert name in ("provider", "migrate", "local_file", "swift_file")
        with tempfile.TemporaryDirectory(prefix="dl-accounts-") as tmp:
            trial = Keys(Path(tmp))
            getattr(trial, name)()
            trial.assert_clean()
