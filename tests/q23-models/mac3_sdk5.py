"""只用主线公布的 mac3 与 sdk5。缺任一标记立即退出，不轮询或回退。"""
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
assert mode in ("--check", "--run", "--readers")
assert sys.platform == "darwin" and base / "home" == Path.home()
markers = [lead / name for name in ("mac3.ready", "sdk5.ready")]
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
assert lib.parent.parent == Path("build").resolve() and lib.parent.name == "q23-e"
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

out = Path(tempfile.mkdtemp(prefix="mac3-",dir=r))
print("证据",out)
paths = {Path(x.split("  ",1)[1]) for x in (r/"fix/inputs.sha256").read_text().splitlines()}
paths.update(p for p in t.iterdir() if p.is_file())
paths.update(markers)
snapshots = [lead / ("mac3-"+tag+".json") for tag in ("before","after")]
paths.update(snapshots)
before,after = [json.loads(x.read_text()) for x in snapshots]
diff = sorted(x for x in before.keys() | after.keys() if before.get(x)!=after.get(x))
print("主线清单差异",diff)
assert all(x.startswith("tests/") and not x.startswith("tests/q23-models/") for x in diff)
for p in paths:
    if str(p) in after and not str(p).startswith("tests/q23-models/"):
        assert digest(p)==after[str(p)],p
paths.update(pins)
manifest = {p:digest(p) for p in sorted(paths) if p not in (r/"fix/mac1-preferences.swift",r/"fix/mac1-desktop.h")}
(out/"inputs.sha256").write_text("".join(f"{sha}  {p}\n" for p,sha in manifest.items()))
results = {}
def run(tag,script,*args,env=None):
    assert all(digest(p)==sha for p,sha in pins.items())
    cmd=[sys.executable,"-Bu",str(script),*map(str,args)]
    with (out/(tag+".log")).open("x") as f:
        print("RUN",cmd,file=f,flush=True)
        status=subprocess.run(cmd,env=env,stdin=subprocess.DEVNULL,stdout=f,stderr=subprocess.STDOUT,timeout=500).returncode
    print(tag,status)
    results[tag]=status
    (out/"results.json").write_text(json.dumps(results,indent=2)+"\n")
    return status==0

if not run("preferences",t/"preferences.py",lib,base):
    sys.exit(1)
debug=app/"MacOS/Dunlin Copilot.debug.dylib"
reader=base/"bundle"
# 两个读取器各自拥有专用 HOME，测试根与 HOME 的断言保持不变。
home=reader/"home"
home.mkdir(parents=True,mode=0o700)
run("bundle-reader",t/"preferences.py",debug,reader,env=dict(os.environ,HOME=str(home),CFFIXED_USER_HOME=str(home)))
if mode=="--readers":
    def passes(tag):
        return [x for x in (out/(tag+".log")).read_text().splitlines() if x.startswith("PASS ")]
    assert len(passes("preferences"))==18 and passes("preferences")==passes("bundle-reader")
    assert all(digest(p)==sha for p,sha in manifest.items())
    print("PASS 两个读取器 18 例逐项一致")
    sys.exit(int(any(results.values())))
run("bundle-meter","tests/desktop_model_switch_meter.py",debug)
run("meter","tests/desktop_model_switch_meter.py",lib)
run("switch",t/"switch.py",cli,lib,base)
# 仅执行原包拒绝段，主动同意后的价格传输已在独立离线夹具覆盖。
source=(t/"price.py").read_text()
boundary="# 复用原测试的闭合 HTTP 夹具"
assert source.count(boundary)==1
negative=base/"decline.py"
negative.write_text("import sys\nsys.path.insert(0,"+repr(str(t.parent))+")\n"+source.split(boundary)[0])
print("decline input",digest(negative))
run("decline",negative,cli,lib,base)
if run("compile",t/"host.py",base,lib):
    run("gui",t/"cross.py",cli,lib,base)
run("edge",t/"edge.py",cli,lib,base)
run("controls","tests/cli_desktop_controls.py",cli,lib,"chat_settings")
# 只替换负例中的禁测认证标签，保留命令拒绝和全部原断言。
def isolated(tag, edits):
    path=Path("tests/cli_desktop_"+tag+".py")
    source=path.read_text()
    for old,new in edits:
        assert source.count(old)==1
        source=source.replace(old,new)
    assert "chatgpt" not in source.lower()
    dest=base/(tag+".py")
    dest.write_text("import sys\nsys.path.insert(0,"+repr(str(t.parent))+")\n"+source)
    print(tag,digest(dest),flush=True)
    run(tag,dest,cli,lib)
isolated("models",[("chatgpt-account","invalid-account")])
run("providers","tests/cli_desktop_providers.py",cli,lib)
run("discovery","tests/cli_desktop_discovery.py",cli,lib)
run("budget",t/"signed_budget.py",cli,lib)
isolated("batch",[('endpoint="https://api.openai.com/v1", protocolName="responses"','endpoint="https://api.deepseek.com/anthropic", protocolName="anthropic"'),("chatgpt-account","deepseek-account")])
assert all(digest(p)==sha for p,sha in manifest.items()), "验收过程中输入变更"
sys.exit(int(any(results.values())))
