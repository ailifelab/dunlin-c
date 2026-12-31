"""每个操作另开进程；账号只在内存中构造，跨进程只共享不含凭据的代次标签。"""
import os
from pathlib import Path
import subprocess
import sys
import tempfile

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from cli_desktop_accounts import Case, catalog_ids, cli, endpoints, fixture, protocols, safe

work = Path(os.environ["VWORK"])
assert work == Path(__file__).resolve().parents[2]/"reports/q23/vault/.work"
assert fixture == str(work/"bin/dunlin-accounts-fixture") and cli == str(Path(os.environ["CLI"]).resolve())
assert subprocess.check_output([fixture, "help"], env=dict(os.environ, Q21_ACCOUNTS_PROBE="1")) == \
    b"isolated official account fixture v1\n"


def swift(case, kind, mode, fault=""):
    assert kind in ("kimi", "deepseek")
    i = len(case.events())
    p = subprocess.run([work/"bin/logic", kind, mode], env=dict(case.env, Q21_ACCOUNTS_FAULT=fault),
                       cwd=case.base, stdin=subprocess.DEVNULL, capture_output=True, timeout=28)
    safe(p.stdout)
    print(p.stdout.decode(), end="")
    effects = case.events()[i:].replace("r", "")
    print("effects", kind, mode, effects or "none", "exit", p.returncode)
    if p.returncode:
        # 崩溃栈可能含参数的内存字节；保留源行和退出码，不复制内存。
        for line in p.stderr.splitlines():
            if b"Assertion failed" in line or b"Fatal error" in line or b"failed: file" in line:
                safe(line)
                print(line.decode(errors="replace"))
        raise AssertionError((kind, mode, p.returncode))
    assert not p.stderr
    if mode in ("locked", "unsigned", "no-plan", "changed"):
        assert not effects
    elif mode == "expired":
        assert effects == "usg"
    elif mode == "logout":
        assert effects == ("odl" if kind == "deepseek" else "d")
    elif mode == "migrate":
        assert effects == "ts"
    elif mode == "new":
        assert effects.count("b") == 2 and effects.count("g") == effects.count("s") == 1
    elif mode == "read":
        assert effects.count("g") == 5 and effects.count("b") == 1 and not set("sdue").intersection(effects)
    for file in case.root.rglob("*"):
        if file.is_file():
            raw = file.read_bytes()
            if b"fixture-private-" in raw:
                print("classification", "label" if b"fixture-private-name" in raw else "unexpected", "registry label", any(m.get("name") == "fixture-private-name" for m in case.registry()["models"]), "additional private markers", b"fixture-private-" in raw.replace(b"fixture-private-name", b""))
            assert not any(s in raw for s in (b"fixture-private-", b"FIXTURE-USER", b"refresh_token", b"access_token"))


def public_check(case, kind, revision, count):
    status = case.plain("account-status", kind)
    assert status["configured"] and status["revision"] == revision and status["linkedModels"] == count
    assert case.available(kind)["connected"]
    snapshot = case.registry()
    provider, = snapshot["providers"]
    assert provider["endpoint"] == endpoints[kind] and provider["protocolName"] == protocols[kind]
    assert provider["authentication"] == kind+"-account" and len(snapshot["models"]) == count
    for row in snapshot["models"]:
        assert row["providerID"] == provider["id"] and all(row[f] == provider[f] for f in (
            "authentication", "credentialID", "credentialRevision", "endpoint", "protocolName"))
    print("PASS bundle account-status, synthetic account-available, SDK exact linked references",
          kind, "revision", revision, "models", count)
    return snapshot


def main():
    for kind in ("kimi", "deepseek"):
        with tempfile.TemporaryDirectory(prefix="dl-accounts-") as tmp:
            case = Case(Path(tmp))
            swift(case, kind, "new")
            count = 2 if kind == "kimi" else 1
            saved = public_check(case, kind, 2, count)
            assert saved["providers"][0]["credentialRevision"] == 1
            assert saved["models"][0]["model"] == catalog_ids[kind]
            assert saved["models"][0]["advertisedOutputLimit"] == 512
            case.perform("logout", kind, effects="odl" if kind == "deepseek" else "d")
            swift(case, kind, "unsigned")
            assert case.registry() == saved
            print("PASS Swift to CLI logout to Swift retains configuration", kind)
        with tempfile.TemporaryDirectory(prefix="dl-accounts-") as tmp:
            case = Case(Path(tmp))
            case.seed(kind)
            case.perform("connect", kind, effects="w")
            case.perform("add-batch", kind, "selected", catalog_ids[kind], "label", "256", effects="gw")
            saved = public_check(case, kind, 2, 1)
            swift(case, kind, "locked", "locked")
            if kind == "chatgpt":
                swift(case, kind, "no-plan", "no-plan")
            if kind != "deepseek":
                swift(case, kind, "expired", "expired")
            swift(case, kind, "read")
            assert case.registry() == saved
            case.seed(kind, "B")
            assert not case.available(kind)["connected"]
            swift(case, kind, "changed")
            rotated = public_check(case, kind, 3, 1)
            assert rotated["providers"][0]["credentialRevision"] == 2
            assert rotated["models"][0]["id"] == "selected"
            swift(case, kind, "logout")
            assert not case.available(kind)["signedIn"] and case.registry() == rotated
            print("PASS CLI to Swift logout to CLI retains configuration", kind)
    with tempfile.TemporaryDirectory(prefix="dl-accounts-") as tmp:
        case = Case(Path(tmp))
        swift(case, "deepseek", "migrate")
        assert case.available("deepseek")["signedIn"] and case.registry()["revision"] == 0
        print("PASS Swift migrated account visible to CLI, no provider implicitly added")


if __name__ == "__main__":
    main()
