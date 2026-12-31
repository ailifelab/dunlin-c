"""macOS 离线联调。参数为 compile.py 生成的命令目录和测试 SDK，不连接公网或账号。"""
from contextlib import closing
import hashlib
import json
import os
from pathlib import Path
import pty
import select
import subprocess
import sys
import tempfile
import time

sys.path.insert(0, str(Path(__file__).resolve().parent))
import cli_desktop_models as m

REFRESH = "profile-pricing-refresh"
LIMIT = 16 * 1024 * 1024
MODEL = "deepseek-flash"
ROOT = Path(__file__).resolve().parents[1]


def link(base):
    # 仅在私有测试副本替换公共 HTTPS 传输。生产程序没有文件、环境或 URL 注入入口。
    directory = Path(m.cli)
    if directory.is_file():
        directory = directory.parent
    commands = [json.loads(line) for line in (directory / "commands.jsonl").read_text().splitlines()]
    compile_cmd, = [cmd for cmd in commands if cmd[-1].endswith("/desktop_providers.o")]
    link_cmd = commands[-1]
    assert compile_cmd[0] == link_cmd[0] == "cc" and link_cmd.count(compile_cmd[-1]) == 1
    assert (directory / "dunlin").is_file()
    obj = str(base / "providers.o")
    subprocess.run(compile_cmd[:-1] + [obj, "-Dah_https_fetch=fixture_fetch"], check=True, cwd=ROOT)
    fake = r'''
#include "dunlin-compact/platform/http_get.h"
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
ah_status fixture_fetch(const char *url,const ah_hooks *hooks,size_t cap,unsigned timeout,
                        ah_https_response *response,char **data){
    assert(!strcmp(url,"https://models.dev/api.json")&&!hooks&&cap==16777216&&timeout==45000);
    FILE *trace=fopen("calls","ab");assert(trace);fputc('x',trace);fclose(trace);
    FILE *f=fopen("reply","rb");assert(f);
    int mode=fgetc(f);
    if(mode=='F'){fclose(f);*data=NULL;return AH_FAILED;}
    *data=malloc(cap+1);assert(*data);
    size_t size=fread(*data,1,cap,f);
    *response=(ah_https_response){.body_bytes=size,.truncated=fgetc(f)!=EOF,
        .status_code=mode=='R'?302:mode=='E'?503:200,.redirect=mode=='R'};
    (*data)[size]=0;fclose(f);
    return AH_DONE;
}
'''
    subprocess.run(["cc", "-mmacosx-version-min=26.0", "-I.", "-Iinclude", "-x", "c", "-c", "-", "-o", base / "fetch.o"],
                   cwd=ROOT, input=fake.encode(), check=True)
    link_cmd[link_cmd.index(compile_cmd[-1])] = obj
    m.cli = str(base / "fixture-cli")
    subprocess.run(link_cmd[:-2] + [base / "fetch.o", "-o", m.cli], check=True, cwd=ROOT)
    assert b"profile-pricing-refresh MODEL" in subprocess.check_output([m.cli, "help"])
    providers = ROOT / "dunlin-copilot/macos/Sources/DunlinApp/Providers"
    host = base / "Host.swift"
    host.write_text('''
import Foundation
@main struct Host {
    static func main() throws {
        let data = FileHandle.standardInput.readDataToEndOfFile()
        let route = ReferencePriceRoute(endpoint: "https://api.deepseek.com/anthropic",
            model: "deepseek-flash", protocolName: "anthropic", authentication: "deepseek-account")
        guard let quote = try? PublicModelPricing.observation(data: data, route: route)
            else { print("null"); return }
        FileHandle.standardOutput.write(try JSONEncoder().encode(quote))
    }
}
''')
    subprocess.run(["swiftc", "-module-cache-path", base / "swift-cache",
                    providers / "PublicModelPricing.swift", providers / "ReferencePriceNumber.swift",
                    host, "-o", base / "swift-price"], check=True)


def catalog(rate):
    provider = dict(id="deepseek", api="https://api.deepseek.com",
                    models={MODEL: dict(id=MODEL, cost=dict(output=999, input="TOKEN"))})
    return m.encode(dict(ignored={"models": {"other": {"id": "other"}}}, deepseek=provider)).replace(
        b'"TOKEN"', rate.encode())


def seed(root):
    root.mkdir()
    project = root.parent / "work"
    project.mkdir()
    provider = dict(id="deepseek-account", name="合成", endpoint="https://api.deepseek.com/anthropic",
                    protocolName="anthropic", authentication="deepseek-account",
                    credentialID="secret-reference", credentialRevision=1)
    model = dict(provider, id="saved", providerID=provider["id"], model=MODEL, maxOutput=128,
                 deploymentLimit=32768, outputLimit=4096, contextReserve=128, contextBudget=16384,
                 compactionStrategy="recent", contextPlanningInputLimit=12000)
    other = dict(id="relay", name="其他", endpoint="https://example.invalid/anthropic",
                 authentication="none", protocolName="anthropic")
    with m.writer(root) as (_, store):
        assert m.sdk.dc_bind_identity(store, b"local")
        m.request(store, "config.save", revision=0, providers=[provider, other],
                  models=[model, dict(other, id="wrong", providerID="relay", model=MODEL, maxOutput=128),
                          dict(model, id="unknown", name="未知", model="unlisted")])
        m.decode(m.sdk.dc_confirm_model_deployment(store, b"saved", 1,
                 m.encode(dict(contextLimit=32768, outputLimit=4096))))
        m.request(store, "projects.create", id="proj", name="Project", path=str(project), instructions="",
                  model="saved", policy="noTools", context=[])
        assert m.sdk.dc_add_chat(store, b"topic", b"Topic", os.fsencode(project))
        m.request(store, "chats.update", id="topic", field="model", value="saved")
        m.request(store, "chats.update", id="topic", field="draft", value="PRIVATE_DRAFT")
    return m.registry(root)


def refresh(root, body, code=0, mode=b"S", answer=b"yes\n", fetched=True, during=None):
    # 仅在已重链的测试副本确认固定公共目录提示。不给工具提案或真实请求答复。
    base = root.parent
    assert Path(m.cli) == base / "fixture-cli"
    (base / "reply").write_bytes(mode + body)
    trace = base / "calls"
    before = trace.read_bytes()
    master, slave = pty.openpty()
    try:
        with subprocess.Popen(m.command(root, (REFRESH, "saved"), 2), cwd=base, stdin=slave,
                              stderr=slave, stdout=subprocess.PIPE) as proc:
            try:
                prompt = b""
                while b"[y/N]" not in prompt:
                    ready = select.select([master, proc.stdout], [], [], 12)[0]
                    assert master in ready, (proc.poll(), prompt, proc.stdout.read(256) if proc.stdout in ready else "")
                    prompt += os.read(master, 4096)
                assert b"Identity local, revision 2" in prompt and b"profile-pricing-refresh saved" in prompt
                assert b"GET https://models.dev/api.json without credentials" in prompt and b"deepseek-flash" in prompt
                assert all(x not in prompt for x in m.private) and trace.read_bytes() == before
                if during:
                    during()
                os.write(master, answer)
                output = proc.communicate(timeout=25)[0]
                result = m.checked(proc, output, b"", code, REFRESH)
            finally:
                if proc.poll() is None:
                    proc.kill()
    finally:
        os.close(master)
        os.close(slave)
    assert trace.read_bytes() == before + (b"x" if fetched else b"")
    return result


def check(root):
    base = root.parent
    (base / "calls").touch()
    before = seed(root)
    assert before["revision"] == 2
    args = (REFRESH, "saved")
    price = lambda: m.call(root, "profile-pricing", "saved")
    advice = lambda: m.call(root, "profile-advice", "saved", "topic", rev=2)
    missing = price()
    assert not missing["available"] and not advice()["adviceAvailable"]
    m.call(root, *args, code=64)
    m.call(root, *args, body=b"yes\n", rev=2, code=64)
    m.call(root, "--stdin", *args, body=b"yes\n", rev=2, code=64)
    m.call(root, *args, "https://example.invalid", rev=2, code=64)
    master, slave = pty.openpty()
    try:
        for profile, rev, principal, code in (("wrong", 2, "local", 1), ("unknown", 2, "local", 1),
                                               ("saved", 1, "local", 69), ("saved", 2, "foreign", 69)):
            rejected = subprocess.run(m.command(root, (REFRESH, profile), rev, principal), cwd=base,
                                      stdin=slave, stderr=slave, stdout=subprocess.PIPE, timeout=10)
            m.checked(rejected, rejected.stdout, b"", code, REFRESH)
            if code == 1:
                assert b"route or model" in rejected.stdout
            assert not select.select([master], [], [], 0)[0]
    finally:
        os.close(master)
        os.close(slave)
    refresh(root, b"", code=1, answer=b"n\n", fetched=False)
    with m.writer(root):
        refresh(root, b"", code=69, fetched=False)

    def switch_back():
        # 确认期间不得独占写者；同名身份切出再切回后，旧提示也必须作废。
        with m.writer(root) as (catalog_handle, _):
            def change(**payload):
                return m.decode(m.sdk.dc_identity_request(catalog_handle, m.encode(payload)))
            rows = change(op="create", id="other", name="备用", kind="person", members=[])
            for principal in ("other", "local"):
                epoch = next(row["epoch"] for row in rows if row["selected"])
                rows = change(op="select", id=principal, epoch=epoch)

    refresh(root, catalog("1"), code=69, fetched=False, during=switch_back)
    assert not (base / "calls").read_bytes() and price() == missing
    print("PASS confirmation, identity, writer, revision and fixed arguments")
    oracle = lambda body: json.loads(subprocess.check_output([base / "swift-price"], input=body, timeout=30))
    for rate in ("0", "0.15000", "1e-18", "0.123456789012345678", "15E-2"):
        body = catalog(rate)
        if rate == "15E-2":
            body = body.replace(b'"input"', b'"in\\u0070ut"')
        native = oracle(body)
        start = int(time.time())
        actual = refresh(root, body)
        assert actual == price() and actual["available"] and not actual["actualUsage"]
        assert actual["provider"] == native["provider"] and actual["model"] == native["model"]
        assert actual["inputRate"] == native["inputRate"] and actual["currency"] == "USD"
        assert start <= actual["observedAt"] <= int(time.time())
        assert actual["validUntil"] == actual["observedAt"] + 21600
        # 辅助连接退出时由 SDK 写者维持 WAL，避免下一次只读打开缺失旁文件。
        with m.writer(root), closing(m.fixture_connect(root / "conversations.sqlite")) as db:
            binding, = db.execute("SELECT binding FROM configuration_reference_quotes WHERE model='saved'").fetchone()
            assert json.loads(binding)["catalogSHA256"] == native["catalogSHA256"] == hashlib.sha256(body).hexdigest()
            assert actual["sourceHash"] == hashlib.sha256(binding.encode()).hexdigest()
    assert advice()["adviceAvailable"] and m.registry(root) == before
    print("PASS native Swift parser parity, zero, exact decimal, exponent, catalog hash, SDK clock, USD and advice")
    good = catalog("0.15")
    for bad in [catalog(value) for value in ("null", '"0.15"', "-0", "-1", "1e-30", "0.1234567890123456789")] + [
            good.replace(b'"input"', b'"absent"'), good.replace(b'"input"', b'"input":3,"input"'),
            good.replace(b"api.deepseek.com", b"example.invalid"), good.replace(b"deepseek-flash", b"wrong"),
            good.replace(b'"id": "other"', b'"id": 2'),
            good[:-1], good + b"\0"]:
        assert oracle(bad) is None, bad[:200]
        refresh(root, bad, code=1)
        assert price() == actual
    for mode in (b"F", b"E", b"R"):
        refresh(root, good, code=1, mode=mode)
        assert price() == actual
    refresh(root, good.ljust(LIMIT + 1), code=1)
    assert price() == actual and advice()["adviceAvailable"]
    print("PASS offline, HTTP error, redirect, oversize, malformed, duplicate or missing input preserve prior quote")
    # 在隔离库平移 SDK 产生的六小时窗口，保持绑定内容、记录及来源摘要一致。
    with m.writer(root), closing(m.fixture_connect(root / "conversations.sqlite")) as db:
        raw, binding = db.execute("SELECT record,binding FROM configuration_reference_quotes WHERE model='saved'").fetchone()
        record = json.loads(raw)
        expired = int(time.time()) - 1
        for key, dt in (("observedAt", expired - 21600), ("validUntil", expired)):
            binding = binding.replace(str(record[key]), str(dt))
            record[key] = dt
        record["id"] = record["sourceHash"] = hashlib.sha256(binding.encode()).hexdigest()
        db.execute("UPDATE configuration_reference_quotes SET record=?, binding=? WHERE model='saved'",
                   (json.dumps(record), binding))
        db.commit()
        assert price() == missing
    assert not advice()["adviceAvailable"]
    assert refresh(root, good.ljust(LIMIT)) == price() and advice()["adviceAvailable"]
    assert m.registry(root) == before
    print("PASS expired quote excluded from display and advice, exact 16 MiB refresh restores both")

    def change_config():
        m.call(root, "model-update", "saved", "name", "新名称", rev=2)

    refresh(root, good, code=69, fetched=False, during=change_config)
    assert m.registry(root)["revision"] == 3
    print("PASS identity epoch and profile revision changes during review prevent the GET")


if __name__ == "__main__":
    assert __debug__ and sys.platform == "darwin"
    os.umask(0o077)
    with tempfile.TemporaryDirectory(prefix="pricing-") as folder:
        base = Path(folder).resolve()
        for key in ("HOME", "CFFIXED_USER_HOME", "TMPDIR", "XDG_CONFIG_HOME", "XDG_DATA_HOME",
                    "XDG_CACHE_HOME", "XDG_STATE_HOME", "CLANG_MODULE_CACHE_PATH"):
            os.environ[key] = str(base)
        os.environ["DEVELOPER_DIR"] = "/Applications/Xcode.app/Contents/Developer"
        link(base)
        check(base / "root")
