"""只用隔离 SDK、合成槽、内存账号和本地传输进行双向读回。"""
import hashlib
import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile

from accounts import Case, catalog_ids, cli, safe, work

command = work/"bin/command"
native = work/"bin/native"
official = ("kimi", "deepseek")
for binary in (command, native):
    assert binary.resolve() == binary
    symbols = subprocess.check_output(["nm", "-gu", binary])
    assert b"SecItem" not in symbols and b"SecKeychain" not in symbols
    print("INPUT", binary.name, hashlib.sha256(binary.read_bytes()).hexdigest())


def guard(raw):
    safe(raw)
    assert b"synthetic-private-" not in raw and b"ofm-aaaa" not in raw


class Trial(Case):
    def __init__(self, base, kind):
        assert kind in official+("api", "none", "solo", "key")
        super().__init__(base)
        self.kind = kind
        self.wire = catalog_ids.get(kind, "wire")
        self.target = kind+"-account" if kind in official else ("model:solo" if kind == "solo" else kind)
        self.env.update(Q23_KIND=kind, Q23_WIRE=self.wire, Q23_HTTP="200")
        self.shared = self.base/"slots"
        self.legacy = self.base/"legacy"
        self.shared.mkdir()
        self.legacy.mkdir()

    def execute(self, binary, args, code=0, status=200, fault="", vault="", effects=None):
        i = len(self.events())
        proc = subprocess.run([binary, *map(str, args)], cwd=self.base, capture_output=True, input=b"", timeout=15,
                              env=dict(self.env, Q23_HTTP=str(status), Q21_ACCOUNTS_FAULT=fault, Q23_VAULT=vault))
        guard(proc.stdout)
        change = self.events()[i:]
        label = next((s for s in args if str(s).startswith(("provider-", "model-"))), args[0])
        print(binary.name, self.kind, label, status, vault or fault, "exit", proc.returncode, "events", change or "-")
        if proc.returncode != code or proc.stderr:
            for line in proc.stderr.splitlines():
                if b"Assertion failed" in line or b"Fatal error" in line:
                    print("diagnostic", line.split(b"file ")[-1][:160].decode(errors="replace"))
            if binary == native:
                print(proc.stdout.decode())
            raise AssertionError((self.kind, label, code, proc.returncode, len(proc.stderr)))
        if effects is not None:
            assert change.replace("r", "").replace("R", "") == effects, (change, effects)
        if binary == native:
            assert b"PASS" in proc.stdout and b"FAIL" not in proc.stdout
            print(proc.stdout.decode().strip())
            return
        assert len(proc.stdout.splitlines()) == 1
        answer = json.loads(proc.stdout)
        if code:
            assert answer.get("status") == "error" and answer.get("text")
        return answer

    def gui(self, *args, **kwargs):
        return self.execute(native, args, **kwargs)

    def probe(self, op, code=0, **kwargs):
        rev = self.registry()["revision"]
        return self.execute(command, [*self.base_args, "--revision", rev, "provider-"+op, self.target], code, **kwargs)

    def prepare(self):
        if self.kind in official:
            self.seed(self.kind)
            self.perform("connect", self.kind, effects="w")
            cfg = self.registry()
            cfg["providers"][0]["testModel"] = self.wire
            self.save(cfg)
            return
        cfg = self.registry()
        entry = dict(name=self.kind, id=self.kind, protocolName="chat", authentication="bearer")
        if self.kind == "none":
            entry.update(endpoint="http://127.0.0.1:39721/v1", authentication="none")
        else:
            solo = self.kind == "solo"
            ref = "ck"+("b" if solo else "a")*32
            entry.update(credentialID=ref, credentialRevision=1,
                         endpoint="https://api.moonshot.cn/v1" if solo else "https://api.deepseek.com/v1")
            (self.shared/ref).write_text("1" if solo else "0")
        if self.kind == "solo":
            cfg["models"] = [dict(entry, model=self.wire, maxOutput=256)]
        else:
            cfg["providers"] = [dict(entry, testModel=self.wire)]
        self.save(cfg)

    def assert_clean(self):
        for f in self.root.rglob("*"):
            if f.is_file():
                raw = f.read_bytes()
                assert not any(x in raw for x in (b"synthetic-private-", b"fixture-private-", b"ofm-aaaa",
                                                  b"access_token", b"refresh_token", b"Reply with OK."))

    def run_probes(self):
        self.prepare()
        saved = self.registry()
        kind = self.kind
        solo = kind == "solo"
        if not solo:
            outcome = self.probe("check", effects="")
            assert outcome["credential"] == ("not_required" if kind == "none" else "available")
        self.gui("check", effects="")
        if kind == "none":
            self.probe("usage", code=1, effects="")
            self.gui("deny-usage", effects="")
        else:
            for status in (200, 401, 403, 429, 0, 200):
                answer = self.probe("usage", code=0 if status == 200 else 1, status=status, effects="Q")
                if status == 200:
                    data = answer["usage"]
                    if kind == "kimi":
                        assert data["windows"][0]["remainingPercent"] == 75
                    else:
                        assert data["balances"][0]["amount"] == {"api": "37", "solo": "38", "deepseek": "39"}[kind]
                        assert data["balances"][0]["currency"] == "CNY"
                    if solo:
                        assert answer["modelID"] == "solo"
                else:
                    assert {401: "denied", 403: "denied", 429: "rate limit", 0: "no usage response"}[status] in answer["text"]
                self.gui("usage", status=status, effects="Q")
            if kind in official:
                self.gui("mismatch", effects="")
            assert self.registry() == saved
            print("PASS", kind, "usage status projections, one request each, no writes")
        if not solo:
            for status in (200, 401, 403, 429, 200):
                answer = self.probe("test", code=0 if status == 200 else 1, status=status, effects="P")
                if status == 200:
                    assert answer["status"] == "passed" and answer["httpStatus"] == status
                else:
                    assert str(status) in answer["text"]
                row, = self.registry()["connectionTests"]
                assert row["httpStatus"] == status and row["model"] == self.wire
                self.gui("history", status=status, effects="")
                self.gui("test", status=status, effects="P")
                current, = self.registry()["connectionTests"]
                assert current["id"] != row["id"] and current["httpStatus"] == status and current["model"] == self.wire
                assert current["status"] == ("passed" if status == 200 else "failed")
            print("PASS", kind, "Swift and CLI generations, distinct durable IDs, correct route, one POST each")
        if kind != "none":
            before = self.registry()
            if kind in official:
                self.seed(kind, "B")
                deny = {}
            else:
                deny = dict(vault="locked")
            self.gui("blocked", effects="", **deny)
            self.probe("usage", code=1, effects="", **deny)
            self.gui("deny-usage", effects="", **deny)
            if not solo:
                self.probe("check", code=1, effects="", **deny)
                self.probe("test", code=1, effects="", **deny)
                self.gui("deny-test", effects="", **deny)
            assert self.registry() == before
            print("PASS", kind, "changed account or locked slot denies before transport or history")
        assert all(self.registry()[f] == saved[f] for f in ("providers", "models", "revision"))
        self.assert_clean()
        print("PASS", kind, "no settings change, no private text persisted")


if __name__ == "__main__":
    for name in os.environ.get("Q23_CASES", "api none solo kimi deepseek").split():
        with tempfile.TemporaryDirectory(prefix="dl-accounts-") as base:
            Trial(Path(base), name).run_probes()
