"""绑定 mac3 原包和 sdk5。仅编译私有宿主，沿用已验收的原场景与断言。"""
import json
from pathlib import Path
import re
import sys

sys.path.insert(0,str(Path(__file__).resolve().parent))
import lab

ROOT = lab.ROOT
LEAD = ROOT/"reports/q23/lead"
SDK = ROOT/"build/q23-e/libdunlin-test.dylib"
DEBUG = lab.CONTENTS/"MacOS/Dunlin Copilot.debug.dylib"
lab.OUT = lab.OUT/"mac3"
lab.BUILD = lab.BUILD/"mac3"


def read_inputs():
    # 按主线程给出的就绪文件绑包。额外记录编入宿主和桥的输入，避免跨批误用。
    before, after = [json.loads((LEAD/f"mac3-{name}.json").read_text()) for name in ("before","after")]
    delta = {k for k in before.keys() | after.keys() if before.get(k) != after.get(k)}
    assert delta == {"tests/q23-timeout/progress_audit.py"} and not delta.intersection(before), delta
    official = {}
    for name, base, minimum in (("mac3.ready",lab.CONTENTS,4), ("sdk5.ready",ROOT,1),
                               ("mac3-verify.log",lab.APP,9)):
        text = (LEAD/name).read_text()
        rows = re.findall(r"^([a-f0-9]{64})  (.+)$", text, re.M)
        assert len(rows) == minimum, (name,len(rows))
        if name=="mac3.ready":
            assert "** BUILD SUCCEEDED **" in text
        for sha, filename in rows:
            path = base/filename
            assert path.resolve().is_relative_to(base.resolve()) and path.is_file()
            assert official.setdefault(path,sha)==sha
    assert {lab.CLI,lab.NESTED,SDK,DEBUG} <= official.keys()
    meta=SDK.parent/"inputs.json"
    sdk=json.loads(meta.read_text())
    assert sdk["artifact"] == dict(path=lab.rel(SDK),sha256=official[SDK])
    assert len({r["path"] for r in sdk["inputs"]})==len(sdk["inputs"])
    for item in sdk["inputs"]:
        if item["path"] in before:
            assert item["sha256"]==before[item["path"]], item["path"]
        else:
            assert item["path"].startswith("build/"), item["path"]
    files = {lab.SOLO,meta,lab.JS/"lib/libjson-c.a",lab.CONTENTS/"Info.plist",*official}
    files.update(p for p in lab.HELPER.rglob("*") if p.is_file())
    files.update(LEAD/f for f in ("mac3.ready","sdk5.ready","mac3-before.json","mac3-after.json","mac3-verify.log"))
    files.update(p for p in lab.HERE.glob("*") if p.suffix in (".py",".swift"))
    files.update([ROOT/"reports/q22/parity/MATRIX.md",ROOT/"docs/q22-macos.md",ROOT/"reports/q22/REPORT.md"])
    paths = ["scripts/macos-embedded-command.c","dunlin-command/src/main.c","dunlin-command/src/input.c",
             "dunlin-command/src/desktop_views.inc","dunlin-command/src/desktop_remote_settings.inc",
             "dunlin-command/src/mcp/main.c","modules/local_transport/socket.c","modules/mcp_server/server.c",
             "desktop/workspace_commands.c","desktop/workspace.c","dunlin-compact/platform/session.c",
             "dunlin-compact/platform/macos/workspace_local_bundle.c","include/dunlin/compact/runtime.h",
             "include/dunlin/identity.h","include/dunlin/native_task_service.h","include/dunlin/local_transport.h",
             "tests/mcp_server.py","tests/mcp_server_negative.py","tests/cli.py","tests/cli_machine.py",
             "tests/model_e2e.py","tests/mock_model.py","docs/mcp-server.md","Makefile"]
    paths += ["dunlin-command/src/desktop_features.inc","dunlin-command/src/desktop_workspace.inc",
              "dunlin-command/src/desktop_settings.inc"]
    paths += [lab.rel(lab.SW/p) for p in ("Extensions/InboundMCPHost.swift","Settings/SettingsCommandEnvironment.swift",
             "Settings/CommandRequestRead.swift","Settings/SettingsView.swift","Workspace/WorkspaceStore.swift",
             "Workspace/ProjectStore.swift","Providers/Models.swift")]
    paths += [lab.rel(lab.MAC/"CDesktop/module.modulemap")]
    paths += [p for p in before if p.startswith(("dunlin-compact/runtime/","modules/native_task_service/"))
              and p.endswith((".c",".inc"))]
    assert all(p in before for p in paths)
    files.update(ROOT/p for p in paths)
    values={lab.rel(p):lab.digest(p) for p in sorted(files)}
    for p, sha in official.items():
        assert values[lab.rel(p)]==sha, p
    for name,sha in values.items():
        if name in before:
            assert sha==before[name],name
    return values


class Mac3(lab.Lab):
    def run(self,args,*rest,**kw):
        # 调试库使用 @rpath。只给私有测试进程添加原包内的只读搜索路径。
        if args[0]==lab.TOOLS/"swiftc" and DEBUG in args:
            args=[*args,"-Xlinker","-rpath","-Xlinker",DEBUG.parent]
        return super().run(args,*rest,**kw)

    def binding(self, ref):
        package=self.out if ref is None else lab.OUT/ref
        record=json.loads((package/"link.json").read_text())
        assert record==dict(path=lab.rel(lab.LIB),sha256=lab.digest(lab.LIB))
        self.log("binding",**record)

    def link(self):
        lab.build(self)
        binary=self.dir/lab.PROBE
        links,_=self.run([lab.TOOLS/"otool","-L",binary])
        assert (str(SDK) in links)==(lab.LIB==SDK)
        assert ("@rpath/"+DEBUG.name in links)==(lab.LIB==DEBUG)
        root=self.dir/"loader-check"
        root.mkdir()
        # 加载日志只对私有探针生效，不改变应用与 CLI 的环境。
        self.env["DYLD_PRINT_LIBRARIES"]="1"
        try:
            out,err=self.run([binary,root,"--no-service"])
        finally:
            self.env.pop("DYLD_PRINT_LIBRARIES")
        assert json.loads(out)["identity"]=="local"
        assert str(lab.LIB) in err and str(SDK if lab.LIB==DEBUG else DEBUG) not in err
        lab.save(self.out/"link.json",dict(path=lab.rel(lab.LIB),sha256=lab.digest(lab.LIB)))
        self.binding(None)
        self.passed("mac3 original dynamic library loaded by private probe",linked=lab.rel(lab.LIB))


def main(tag,mode,source,*args):
    assert source in ("sdk","debug")
    lab.LIB=SDK if source=="sdk" else DEBUG
    lab.inputs=read_inputs
    if mode=="link":
        case=Mac3(tag)
        case.link()
    elif mode=="compact":
        import compact
        case=Mac3(tag)
        compact.run(case)
    else:
        ref, *tests=args
        case=Mac3(tag,ref)
        case.binding(ref)
        if mode=="env":
            import native
            native.environment(case)
        elif mode=="ipc":
            import bridge
            bridge.run(case)
            if source=="sdk":
                for name in ("mcp_server.py","mcp_server_negative.py"):
                    case.run([sys.executable,"-IBu",ROOT/"tests"/name,SDK,case.bins/"dunlin-mcp"],timeout=60)
                    case.passed("I01 existing "+name)
        elif mode=="cross":
            import cross
            assert tests
            for name in tests:
                assert name in ("peer","hold","forks")
                root=case.dir/name
                root.mkdir()
                getattr(cross,name)(case,root)
        elif mode=="routing":
            import mac3_routing
            mac3_routing.run(case)
        elif mode=="extra":
            import mac2_extra
            mac2_extra.run(case,tests)
        else:
            raise ValueError(mode)
    case.finish()


if __name__=="__main__":
    main(*sys.argv[1:])
