"""Q23 进程分工。每批使用唯一目录，禁止继承外部身份、模型和代理。"""
from pathlib import Path
import datetime
import hashlib
import json
import os
import plistlib
import re
import resource
import select
import shutil
import subprocess
import sys
import time

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[1]
BUILD = ROOT / ".tmp/q23-process"
OUT = ROOT / "reports/q23/process"
from os import getuid
from pwd import getpwuid
APP = (Path(getpwuid(getuid()).pw_dir) / "Library/Developer/Xcode/DerivedData/DunlinCopilot-gavzkqymwvtxlgekbndwqoaqdeya/Build/Products/Debug/Dunlin Copilot.app")
CONTENTS = APP / "Contents"
CLI = CONTENTS / "MacOS/dunlin"
NESTED = CONTENTS / "Helpers/Dunlin Command.app/Contents/MacOS/dunlin"
HELPER = CONTENTS / "Helpers/Dunlin Project Command.app"
LIB = ROOT / "build/q22-h/libdunlin-test.dylib"
SOLO = ROOT / "build/desktop/xcode-Debug/dunlin"
MAC = ROOT / "dunlin-copilot/macos/Sources"
SW = MAC / "DunlinApp"
XCODE = Path("/Applications/Xcode.app/Contents/Developer")
TOOLS = XCODE / "Toolchains/XcodeDefault.xctoolchain/usr/bin"
JS = ROOT / "build/native-deps/macos26"
PROBE = Path("Probe.app/Contents/MacOS/Probe")


def digest(p):
    h = hashlib.sha256()
    with p.open("rb") as f:
        for data in iter(lambda: f.read(1024 * 256), b""):
            h.update(data)
    return h.hexdigest()


def rel(p):
    return str(p.relative_to(ROOT)) if p.is_relative_to(ROOT) else str(p)


def save(path, value):
    with path.open("x") as f:
        json.dump(value, f, ensure_ascii=False, indent=2, sort_keys=True)
        f.write("\n")


def utc():
    return datetime.datetime.now(datetime.timezone.utc).isoformat()


def inputs():
    files = [CLI, NESTED, SOLO, LIB, CONTENTS/"MacOS/Dunlin Copilot",
             CONTENTS/"MacOS/Dunlin Copilot.debug.dylib", CONTENTS/"Info.plist",
             JS/"lib/libjson-c.a", ROOT/"build/q22-h/inputs.json", MAC/"CDesktop/module.modulemap"]
    for base, patterns in [
        (HELPER, ["**/*"]), (HERE, ["*.py", "*.swift"]),
        (SW, ["Extensions/InboundMCPHost.swift","Settings/SettingsCommandEnvironment.swift",
              "Settings/CommandRequestRead.swift","Settings/SettingsView.swift","Workspace/WorkspaceStore.swift",
              "Workspace/ProjectStore.swift","Providers/Models.swift"]),
        (ROOT, ["scripts/macos-embedded-command.c","dunlin-command/src/mcp/main.c",
                "dunlin-command/src/main.c","dunlin-command/src/input.c","dunlin-command/src/desktop_views.inc",
                "dunlin-command/src/desktop_remote_settings.inc","dunlin-compact/platform/session.c",
                "modules/local_transport/socket.c","modules/mcp_server/server.c","modules/native_task_service/*.c",
                "modules/native_task_service/*.inc","desktop/workspace_commands.c","desktop/workspace.c",
                "dunlin-compact/platform/macos/workspace_local_bundle.c","dunlin-compact/runtime/*.c",
                "tests/mcp_server*.py","tests/cli.py","tests/cli_machine.py","tests/mock_model.py","tests/model_e2e.py",
                "include/dunlin/identity.h","include/dunlin/native_task_service.h","include/dunlin/local_transport.h",
                "reports/q22/parity/MATRIX.md","docs/q22-macos.md","reports/q22/REPORT.md",
                "include/dunlin/compact/runtime.h","docs/mcp-server.md","Makefile"])]:
        for pat in patterns:
            hits = [f for f in base.glob(pat) if f.is_file()]
            assert hits, pat
            files.extend(hits)
    return {rel(p): digest(p) for p in files}


class Lab:
    def __init__(self, tag, ref=None):
        assert sys.platform == "darwin" and __debug__
        os.umask(0o077)
        resource.setrlimit(resource.RLIMIT_CORE, (0, 0))
        for name in (tag, ref or tag):
            assert re.fullmatch(r"[a-z0-9-]{1,36}", name)
        assert OUT.resolve() == OUT and BUILD.resolve() == BUILD
        self.dir = BUILD / tag
        self.out = OUT / tag
        self.bins = BUILD / (ref or tag)
        self.dir.mkdir(parents=True)
        self.out.mkdir(parents=True)
        home = self.dir / "home"
        home.mkdir()
        self.env = {k:str(home) for k in ["HOME","CFFIXED_USER_HOME","XDG_CONFIG_HOME","XDG_DATA_HOME",
                                         "XDG_CACHE_HOME","XDG_STATE_HOME","TMPDIR"]}
        self.env.update(PATH="/usr/bin:/bin", LC_ALL="C", NO_PROXY="*", no_proxy="*",
                        DEVELOPER_DIR=str(XCODE), SDKROOT=str(XCODE/"Platforms/MacOSX.platform/Developer/SDKs/MacOSX.sdk"),
                        CLANG_MODULE_CACHE_PATH=str(BUILD/"swift-cache"))
        self.before = inputs()
        if ref:
            b = json.loads((OUT/ref/"binaries.json").read_text())
            for name, sha in b.items():
                assert digest(self.bins/name) == sha, name
            prior = json.loads((OUT/ref/"inputs.json").read_text())
            for name, sha in prior.items():
                if name.endswith((".swift",".dylib",".a",".modulemap")) or "/Helpers/Dunlin Project Command.app/" in name:
                    assert self.before[name] == sha, name
        self.log("start", argv=sys.argv, python=sys.version, env=self.env, machine=os.uname().machine)
        save(self.out/"inputs.json", self.before)

    def log(self, event, **values):
        with (self.out/"raw.jsonl").open("a") as f:
            f.write(json.dumps(dict(utc=utc(), event=event, **values), ensure_ascii=False)+"\n")

    def passed(self, label, **facts):
        self.log("PASS", label=label, **facts)
        print("PASS", label, json.dumps(facts, ensure_ascii=False)[:260], flush=True)

    def run(self, args, code=0, body=b"", cwd=None, timeout=30):
        cmd = [str(x) for x in args]
        self.log("exec", cmd=cmd, cwd=str(cwd or self.dir), stdin=body.decode("utf8", "backslashreplace"))
        r = subprocess.run(cmd, cwd=cwd or self.dir, env=self.env, input=body,
                           stdout=subprocess.PIPE, stderr=subprocess.PIPE, timeout=timeout)
        out, err = (b.decode("utf8","backslashreplace") for b in (r.stdout,r.stderr))
        self.log("exit", rc=r.returncode, stdout=out, stderr=err)
        assert r.returncode == code, (cmd[0], cmd[-2:], r.returncode, out[:370], err[:950])
        return out, err

    def finish(self):
        after = inputs()
        changed = {k:after.get(k) for k in self.before.keys()|after.keys() if self.before.get(k)!=after.get(k)}
        save(self.out/"drift.json",changed)
        self.log("done", drift=list(changed))
        assert not changed, list(changed)


def extract(lab, name, start, end):
    path = SW/name
    source = path.read_text()
    a = source.index(start)
    b = source.index(end, a)
    chunk = source[a:b]
    lab.log("production", path=rel(path), line=1+source[:a].count("\n"), end=source[:b].count("\n"),
            sha256=hashlib.sha256(chunk.encode()).hexdigest())
    return chunk


def production(lab):
    def part(name, start, end):
        return extract(lab,name,start,end)
    store = "Workspace/WorkspaceStore.swift"
    model = "Providers/Models.swift"
    return "\n".join([
        "import AppKit\nimport CDesktop\nimport SwiftUI",
        part(store,"final class NativeStoreReference:", "final class NativeIdentityReference:"),
        part("Extensions/InboundMCPHost.swift","final class NativeMCPService:", "@MainActor final class NativeMCPHost"),
        part(model,"struct WorkspaceReply<","struct ChatMetadata:"),
        part(model,"struct DesktopIdentity:","struct Message:"),
        part("Settings/SettingsView.swift","struct SettingsPanel<","struct SettingsView:"),
        "extension WorkspaceStore {",
        part(store,"  nonisolated func decode<T:", "  func reload("),
        part("Workspace/ProjectStore.swift","  func workspaceRequest<","  func workspaceError("),
        "}"])


def build(lab, reuse=None):
    code = lab.dir/"production.swift"
    code.write_text(production(lab))
    binary = lab.dir/PROBE
    binary.parent.mkdir(parents=True)
    info = dict(CFBundleExecutable="Probe", CFBundleIdentifier="org.dunlin.desktop.acceptance",
                CFBundleName="Probe", CFBundlePackageType="APPL", CFBundleVersion="1", LSUIElement=True)
    (binary.parents[1]/"Info.plist").write_bytes(plistlib.dumps(info))
    dest = binary.parents[1]/"Helpers"/HELPER.name
    # 从真实包只读取得完整签名助手子包，不复制命令入口，不重新签名助手。
    shutil.copytree(HELPER, dest, symlinks=True)
    for p in HELPER.rglob("*"):
        if p.is_file():
            assert digest(p) == digest(dest/p.relative_to(HELPER))
    if reuse:
        # 并行刷新 Xcode 包时，仅在原宿主实际编入的片段、整文件和依赖完全相同时复用。
        assert re.fullmatch(r"[a-z0-9-]{1,36}", reuse)
        prior = json.loads((OUT/reuse/"inputs.json").read_text())
        hashes = json.loads((OUT/reuse/"binaries.json").read_text())
        assert digest(code) == hashes["production.swift"]
        required = [HERE/"probe.swift", HERE/"window.swift", SW/"Settings/CommandRequestRead.swift",
                    SW/"Settings/SettingsCommandEnvironment.swift", LIB, MAC/"CDesktop/module.modulemap",
                    JS/"lib/libjson-c.a", ROOT/"dunlin-command/src/mcp/main.c",
                    ROOT/"dunlin-compact/runtime/json.c", ROOT/"modules/local_transport/socket.c"]
        for item in required:
            assert lab.before[rel(item)] == prior[rel(item)], item
        for target in (binary,lab.dir/"dunlin-mcp"):
            name = str(target.relative_to(lab.dir))
            shutil.copy2(BUILD/reuse/name,target)
            assert digest(target) == hashes[name]
        lab.log("reuse", source=reuse, unchanged=[rel(p) for p in required], swift=digest(code))
    else:
        lab.run([TOOLS/"swiftc","-version"])
        lab.run([TOOLS/"swiftc","-swift-version","5","-parse-as-library","-target","arm64-apple-macosx26.0",
                 "-module-cache-path",BUILD/"swift-cache","-I",MAC/"CDesktop","-Xcc","-I"+str(ROOT/"include"),
                 code,HERE/"probe.swift",HERE/"window.swift",SW/"Settings/CommandRequestRead.swift",
                 SW/"Settings/SettingsCommandEnvironment.swift",LIB,"-o",binary],timeout=180)
    empty = lab.dir/"NoHelper.app"
    shutil.copytree(binary.parents[2], empty, ignore=shutil.ignore_patterns("Helpers"))
    for bundle in (binary.parents[2], empty):
        lab.run(["/usr/bin/codesign","--force","--sign","-","--timestamp=none",bundle])
    if not reuse:
        lab.run([TOOLS/"clang","-std=c11","-D_DARWIN_C_SOURCE","-O1","-I",ROOT/"include","-I",JS/"include",
                 ROOT/"dunlin-command/src/mcp/main.c",ROOT/"dunlin-compact/runtime/json.c",
                 ROOT/"modules/local_transport/socket.c",JS/"lib/libjson-c.a","-o",lab.dir/"dunlin-mcp"])
    binaries = [lab.dir/"dunlin-mcp",code]
    for name in ("Probe.app","NoHelper.app"):
        binaries.extend(f for f in (lab.dir/name).rglob("*") if f.is_file())
    save(lab.out/"binaries.json",{str(f.relative_to(lab.dir)):digest(f) for f in binaries})
    lab.passed("Private production Swift host, signed helper and standalone stdio bridge", reuse=reuse)


if __name__ == "__main__":
    lab = Lab(sys.argv[1])
    build(lab, *sys.argv[2:])
    lab.finish()
