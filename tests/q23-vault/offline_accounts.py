"""在专属管道宿主重跑双向流程，真实包只读账号公开字段和拒绝路径。"""
import os
from pathlib import Path
import subprocess
import tempfile

import accounts
import cli_desktop_accounts as original
from verify_mac2 import cli, digest, sdk, work, verify


class Scoped(original.Case):
    def plain(self, *args, **options):
        assert all("chatgpt" not in v.lower() for v in args)
        assert args[0] in ("identity-init","account-status","account-available","account-migrate",
                           "account-login","account-cancel","account-logout","account-models",
                           "account-connect","account-add-batch","--revision","--stdin")
        return super().plain(*args, **options)

    def tty(self, action, kind, *args, **options):
        assert kind in ("kimi","deepseek")
        return super().tty(action,kind,*args,**options)


def scopes(case):
    initial = case.registry()
    for kind in ("kimi","deepseek"):
        status=case.plain("account-status",kind)
        assert not status["configured"] and status["revision"]==0
        case.plain("account-status",kind,flags=case.base_args[:3],code=64)
        case.plain("account-status",kind,flags=case.base_args[:-1]+["second"],code=69)
        for op in original.commands:
            name="account-"+op
            case.plain(name,kind,"PRIVATE_REF",code=64)
            case.plain("--stdin",name,kind,code=64)
            if op not in ("available","status"):
                case.plain(name,kind,code=64)
        case.plain("--revision","0","account-connect",kind,code=64)
        case.plain("--revision","0","account-add-batch",kind,"m","k3","display","512",code=64)
        case.plain("account-migrate",kind,code=64)
        with case.owned():
            assert case.plain("account-status",kind)==status
            case.plain("account-available",kind,code=69)
        print("PASS bundled CLI",kind,"public status with owner, busy vault, missing or wrong identity, malformed, stdin, no tty")
    assert not case.events() and case.registry()==initial


def cancel(case,kind):
    case.seed(kind)
    case.perform("connect",kind,effects="w")
    snapshot=case.registry()
    other="deepseek" if kind=="kimi" else "kimi"
    with case.tty("login",kind,fault="waiting") as proc:
        proc.answer("login").wait(b"Press Enter or Ctrl-C")
        assert case.plain("account-status",kind)["configured"]
        case.available(kind,code=69)
        case.perform("cancel",other,answer=None,code=1,effects="")
        case.perform("cancel",kind,answer="no",code=1)
        assert case.perform("cancel",kind)["cancelRequested"]
        reply=proc.result()
        assert reply["cancelled"] and not reply["loginCompleted"]
    case.perform("cancel",kind,code=1,answer=None,effects="")
    assert case.available(kind)["connected"] and case.registry()==snapshot
    assert not list(case.root.glob("*.cancel"))
    print("PASS",kind,"pending login, wrong target, decline, cross-terminal cancellation and stale cancellation")


def race(case):
    case.seed("kimi")
    with case.tty("connect","kimi") as tty:
        tty.wait(b"or Enter to decline: ")
        first=case.save(case.registry())
        tty.write("connect").result(69)
    with case.tty("connect","kimi") as tty:
        tty.wait(b"or Enter to decline: ")
        case.seed("kimi","B")
        tty.write("connect").result(69)
    with case.tty("connect","kimi") as tty:
        tty.wait(b"or Enter to decline: ")
        with case.owned():
            tty.write("connect").result(69)
    case.perform("connect","kimi",fault="rejected",code=69,effects="w")
    assert case.registry()==first
    case.perform("connect","kimi",fault="lost-ack",code=1,effects="w")
    committed=accounts.public_check(case,"kimi",first["revision"]+1,0)
    with case.tty("logout","kimi") as tty:
        tty.wait(b"or Enter to decline: ")
        case.seed("kimi","C")
        tty.write("logout").result(69)
    assert "d" not in case.events() and case.registry()==committed
    print("PASS identity store owner, revision, new login while awaiting confirmation, lost reply and stale logout")


def run(test,*args):
    with tempfile.TemporaryDirectory(dir=work/"tmp",prefix="dl-accounts-") as path:
        case=Scoped(Path(path))
        print("RUN",test.__name__,*args)
        test(case,*args)
        print("events",case.events().replace("r","") or "none")


if __name__=="__main__":
    verify()
    assert Path(original.cli)==cli and Path(original.library)==sdk
    # 原始用例依赖的二进制路径先经原入口核对，再切换到匿名管道专属的两份宿主。
    pipe=work/"pipe"
    for name in ("logic","dunlin-accounts-fixture"):
        binary=pipe/"bin"/name
        assert binary.resolve()==binary
        print("BINARY",digest(binary),binary)
    original.fixture=str(pipe/"bin/dunlin-accounts-fixture")
    assert subprocess.check_output([original.fixture,"help"],env=dict(os.environ,Q21_ACCOUNTS_PROBE="1")) == \
        b"isolated official account fixture v1\n"
    accounts.Case=Scoped
    accounts.work=pipe
    section=os.environ["VAULT_TEST"]
    if section=="cross":
        accounts.main()
    elif section=="terminal":
        run(scopes)
        for kind in ("kimi","deepseek"):
            run(Scoped.lifecycle,kind)
            run(Scoped.rotate,kind)
            run(cancel,kind)
        run(Scoped.migration)
        run(Scoped.selections)
        run(race)
    else:
        raise ValueError(section)
    print("PASS",section,"only Kimi and DeepSeek, no TCP callback, no model invocation")
