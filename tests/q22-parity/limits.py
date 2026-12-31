"""同一主体比较 Swift 所用的 C 服务与命令的输入、回读限制。只用本地自有数据。"""
import argparse
import ctypes as C
import json
from pathlib import Path
import subprocess
import sys

sys.path.insert(0, str(Path(__file__).resolve().parent))
from base import HERE, Seed, check, dependencies, digest, entry, executables, isolated, owned, probe, save, tag, trace
sys.path.insert(0, str(HERE.parent))


class Limits(Seed):
    def request(self, method, op, **params):
        fn = getattr(self.lib, "dc_" + method + "_call")
        fn.argtypes, fn.restype = [C.c_void_p, C.c_char_p, C.c_void_p], C.c_void_p
        return self.data(fn(self.db, json.dumps(dict(op=op, **params)).encode(), None), op)

    def memory(self, op, **params):
        return self.data(self.lib.dc_knowledge_call(self.db, json.dumps(dict(op=op, **params)).encode()), op)

    def prepare(self):
        pass


def test(report, cli, library):
    from desktop_catalog_bundle_fixture import create_artifact, encode, signed, signer

    def call(spec, code, body=b"", writing=False):
        before = probe.snapshot(seed.root)
        p = subprocess.run([str(cli), "--json", "--desktop-data", str(seed.root), "--identity", "local",
                            *spec.split()], input=body, timeout=10, capture_output=True)
        changed = probe.diff(before, probe.snapshot(seed.root))
        check(not p.stderr and p.stdout.count(b"\n")==1, ("输出通道异常", spec[:45], p.returncode))
        obj = json.loads(p.stdout)
        check(not any(k in json.dumps(obj, ensure_ascii=False) for k in
                      ("PRIVATE_", "example.invalid", str(seed.root), "publicKey", "https:")), "回包出现私有值")
        row = dict(spec=spec, input_sha256=digest(body), input_bytes=len(body), stdout_sha256=digest(p.stdout),
                   exit_code=p.returncode, changes=changed, reply=obj)
        report["cases"].append(row)
        check(p.returncode == code and (writing or not changed), (spec[:40], p.returncode, changed))
        check(obj.get("status") == "error" if code else obj.get("identity")=="local", "身份或错误回执不符")
        return obj

    with isolated() as root:
        seed = Limits(root, library)
        with seed.writer():
            first = seed.memory("memory.create", id="owned", text="PRIVATE_original", kind="fact", subject="local",
                                scope="global", scopeID="", independent=True, expiresAt=0)
            text = "PRIVATE_新第一行\n第二行"
            check(first["revision"] == 1, "初始记忆版本错误")
            call("--revision 1 --stdin knowledge-memory-edit owned", 64, text.encode())
            corrected = seed.memory("memory.update", id="owned", revision=1, status="proposed", text=text)
            check(corrected["body"]["text"] == text and corrected["revision"] == 2, "未保留多行内容")
            report["memory"] = dict(revision=corrected["revision"], lines=len(text.splitlines()),
                                    text_sha256=digest(text.encode()))
            # 自有主题只有静态颜色令牌，不运行代码或启用插件。
            p = root / "theme"
            p.mkdir(mode=0o700)
            manifest = dict(protocol="dunlin.extension", major=1, packageId="q22-theme", version="1.0.0",
                            kind="theme", displayName="PRIVATE_TITLE", engines=dict(dunlin="desktop@1",host="native-theme"),
                            platforms=["macos"], architectures=["arm64"], capabilities=[], requires=[], dependencies=[],
                            theme=dict(scheme="dark", tokens=dict(accent="#7755ff")))
            (p/"dunlin.json").write_bytes(encode(manifest))
            row, = seed.request("extensions","extensions.import",path=str(p))
            ref = {k:row[k] for k in ("source","package","version")}
            command = "plugin-config " + " ".join(ref.values())
            empty = seed.request("extensions","extensions.config.get",**ref)
            saved = seed.request("extensions","extensions.config.save",**ref, expectedHash=empty["hash"],
                                 config=dict(label="PRIVATE_label",color="blue"))
            value = seed.request("extensions","extensions.config.get",**ref)
            check(value["config"]==dict(label="PRIVATE_label",color="blue") and value["hash"]==saved["hash"]
                  and not value["active"], "配置写入、读回与未启动状态不一致")
            report["plugin"] = dict(keys=sorted(value["config"]), hash=value["hash"], active=value["active"])
            receipt = call(command, 0)
            check(receipt["hash"]==value["hash"] and "config" not in receipt, "配置回读越界或错误")
        check(call(command,0) == receipt, "持锁与释放后配置摘要不同")

    with isolated() as root:
        seed = Limits(root, library)
        url = "https://example.invalid"
        with seed.writer():
            seed.request("catalog","catalog.add",id="owned",title="PRIVATE_source",url=url+"/catalog",
                         publicKey=signer.public)
        # 构造真实的多版本签名目录。第一版用相同包与版本的子集，第二版超过 1 MiB。
        rows = []
        for i in range(310):
            variants = [create_artifact(url, "owned-"+str(i), version="1.0."+str(v))[0] for v in range(6)]
            item = variants[0].copy()
            item["versions"] = [x["versions"][0] for x in variants]
            rows.append(item)
        small = signed(1, rows[:1]).encode()
        big = signed(2, rows).encode()
        check(len(small)<1048576<len(big)<=4194304, "签名夹具没有跨过目标边界")
        for raw, code in [(small,0),(big,64)]:
            result = call("--stdin plugin-source-verify owned " + digest(raw) + " confirm-verify",code,raw,not code)
            if not code:
                check(result["sources"][0]["revision"]==1, "小目录回执异常")
        check(call("plugin-catalog",0)["sources"][0]["revision"]==1, "拒绝后版本变化")
        with seed.writer():
            source, = seed.request("catalog","catalog.verify",id="owned",envelope=big.decode())
            check(source["revision"]==2 and len(source["entries"])==len(rows)
                  and all(len(e["versions"])==6 for e in source["entries"]), "共享服务未接受同一有效目录")
            report["catalog"] = dict(bytes=len(big), sha256=digest(big), revision=2, entries=len(rows),
                                     versions=6*len(rows), algorithm=json.loads(big)["algorithm"])
            check(call("plugin-catalog",0)["sources"][0]["revision"]==2, "命令未读回服务写入")


if __name__=="__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("tag")
    args = parser.parse_args()
    program = executables(None,None)
    files = program + dependencies() + [Path(__file__).resolve(),HERE.parent/"desktop_catalog_bundle_fixture.py",
                                         HERE.parent/"fixture_ed25519.py"]
    out = owned(tag(args.tag))/"limits.json"
    check(not out.exists(), "已有证据")
    log = dict(entry(files), cases=[], errors=[])
    try:
        test(log,*program[:2])
        check(log["inputs"]==trace(files), "程序或测试文件有变动")
    except Exception as err:
        log["errors"].append([type(err).__name__,str(err)[:130]])
    save(out,log)
    print(len(log["cases"]), log["errors"], log.get("catalog"))
    sys.exit(2 if log["errors"] else 0)
