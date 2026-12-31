"""只用主线公布的 mac2 与 sdk2。缺任一标记立即退出，不轮询或回退。"""
from pathlib import Path
import hashlib, json, os, re, subprocess, sys, tempfile

t = Path(__file__).resolve().parent
r = Path("reports/q23/models")
lead = r.parent / "lead"
from os import getuid
from pwd import getpwuid
app = (Path(getpwuid(getuid()).pw_dir) / "Library/Developer/Xcode/DerivedData/DunlinCopilot-gavzkqymwvtxlgekbndwqoaqdeya/Build/Products/Debug/Dunlin Copilot.app/Contents")
cli = app / "MacOS/dunlin"
base = Path(sys.argv[1])
mode = sys.argv[2]
assert mode in ("--check", "--run")
assert sys.platform == "darwin" and base / "home" == Path.home()
markers = [lead / name for name in ("mac2.ready", "sdk2.ready")]
missing = [p.name for p in markers if not p.is_file()]
if missing:
    print("unverified 缺少", *missing, "未启动 CLI 或加载库")
    sys.exit(75)

def digest(path):
    with path.open("rb") as stream:
        return hashlib.file_digest(stream, "sha256").hexdigest()

def receipts(path):
    return dict((name, sha) for sha, name in re.findall(r"^([0-9a-f]{64}) [ *](.+)$",path.read_text(),re.M))

mac, sdk = map(receipts, markers)
name, = [x for x in sdk if re.fullmatch(r"build/q23-[A-Za-z0-9_-]+/libdunlin-test\.dylib",x)]
lib = Path(name).resolve()
assert lib.parent.parent == Path("build").resolve() and lib.parent.name != "q23-a"
pins = {app / key:mac[key] for key in ("MacOS/dunlin","MacOS/Dunlin Copilot.debug.dylib")}
pins[lib] = sdk[name]
old = receipts(r/"mac1-pin.sha256")
assert all(sha not in old.values() for sha in pins.values()), "禁止混入 mac1 产物"
assert "dc_read_macos_preferences(const char *directory,int require_private)" in Path("include/dunlin/desktop.h").read_text()
for path, sha in pins.items():
    assert digest(path) == sha, path
    print(sha,path)
if mode == "--check":
    print("ready 仅哈希检查，未执行任何产品代码")
    sys.exit(0)

out = Path(tempfile.mkdtemp(prefix="mac2-",dir=r))
print("证据",out)
paths = {Path(x.split("  ",1)[1]) for x in (r/"fix/inputs.sha256").read_text().splitlines()}
paths.update(p for p in t.iterdir() if p.is_file())
paths.update(markers)
paths.update(pins)
manifest = {p:digest(p) for p in sorted(paths) if p not in (r/"fix/mac1-preferences.swift",r/"fix/mac1-desktop.h")}
(out/"inputs.sha256").write_text("".join(f"{sha}  {p}\n" for p,sha in manifest.items()))
results = {}
def run(tag,script,*args):
    assert all(digest(p)==sha for p,sha in pins.items())
    cmd=[sys.executable,"-Bu",str(script),*map(str,args)]
    with (out/(tag+".log")).open("x") as f:
        print("RUN",cmd,file=f,flush=True)
        status=subprocess.run(cmd,stdin=subprocess.DEVNULL,stdout=f,stderr=subprocess.STDOUT,timeout=240).returncode
    print(tag,status)
    results[tag]=status
    (out/"results.json").write_text(json.dumps(results,indent=2)+"\n")
    return status==0

if not run("preferences",t/"preferences.py",lib,base):
    sys.exit(1)
run("meter","tests/desktop_model_switch_meter.py",lib)
run("switch",t/"switch.py",cli,lib,base)
run("controls","tests/cli_desktop_controls.py",cli,lib,"chat_settings")
run("models","tests/cli_desktop_models.py",cli,lib)
# 仅执行原包拒绝段，主动同意后的价格传输已在独立离线夹具覆盖。
source=(t/"price.py").read_text()
boundary="# 复用原测试的闭合 HTTP 夹具"
assert source.count(boundary)==1
negative=base/"decline.py"
negative.write_text("import sys\nsys.path.insert(0,"+repr(str(t.parent))+")\n"+source.split(boundary)[0])
run("decline",negative,cli,lib,base)
if run("compile",t/"host.py",base,lib):
    run("gui",t/"cross.py",cli,lib,base)
assert all(digest(p)==sha for p,sha in manifest.items()), "验收过程中输入变更"
sys.exit(int(any(results.values())))
