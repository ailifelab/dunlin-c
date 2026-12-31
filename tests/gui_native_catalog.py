"""离屏编译两端真实的目录发布与调度入口，注入一次性服务故障并与 CLI 的真实投影对照。"""
import argparse
import hashlib
import json
import os
from pathlib import Path
import resource
import shlex
import subprocess
import sys

root = Path(__file__).resolve().parents[1]
parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument("output", type=Path)
parser.add_argument("--source", type=Path, help="对照版 chat.c 和 InboundMCPHost.swift 所在目录")
parser.add_argument("--module-cache", type=Path, help="同次验证专用的 Swift 模块缓存目录")
parser.add_argument("--gtk-only", action="store_true")
parser.add_argument("--sanitize", action="store_true")
options = parser.parse_args()
if options.source:
    options.source = options.source.resolve()
out = options.output.resolve()
out.mkdir(parents=True, exist_ok=False)
os.chdir(root)
resource.setrlimit(resource.RLIMIT_CORE, (0, 0))
for key, directory in (("HOME", "home"), ("CFFIXED_USER_HOME", "home"), ("TMPDIR", "tmp"),
                       ("CLANG_MODULE_CACHE_PATH", "clang"), ("SWIFT_MODULECACHE_PATH", "swift-cache")):
    place = out / directory
    place.mkdir(exist_ok=True)
    os.environ[key] = str(place)
os.environ["SWIFT_BACKTRACE"] = "enable=no"
tests = root / "tests"
mac = root / "dunlin-copilot/macos/Sources"
gtk = (options.source or root / "dunlin-copilot/linux") / "chat.c"
swift = (options.source or mac / "DunlinApp/Extensions") / "InboundMCPHost.swift"
for path in (gtk, swift, root/"dunlin-command/src/desktop_views.inc"):
    print(hashlib.sha256(path.read_bytes()).hexdigest(), path.name, flush=True)

def section(source, a, b):
    start = source.index(a)
    return source[start:source.index(b, start)]

def function(source, name):
    return section(source, name, "\n}") + "\n}\n"

chat = gtk.read_text()
(out / "catalog-json.inc").write_text(section(chat, "static Json *get(Json *obj,", "static gboolean workspace_unbound")
    + section(chat, "static void put(Json *obj,", "/* UI writes only while idle"))
(out / "catalog-gtk.inc").write_text(section(chat, "/* The service thread only admits", "static void project_new_chat"))
cli = (root / "dunlin-command/src/desktop_views.inc").read_text()
providers = (root / "dunlin-command/src/desktop_providers.c").read_text()
(out / "catalog-cli.inc").write_text(function(providers, "static Json *field(")
    + function(cli, "static int add_value(") + function(cli, "static int copy_field(")
    + section(cli, "static Json *public_row(", "static int add_page("))
cc = [os.environ.get("CC", "cc"), "-std=c11", "-Wall", "-Wextra", "-Werror", "-O2", "-Iinclude", "-I"+str(out)]
if sys.platform == "darwin":
    deps = ["-isystem", "/opt/homebrew/opt/glib/include/glib-2.0", "-isystem",
            "/opt/homebrew/opt/glib/lib/glib-2.0/include", "-isystem", "/opt/homebrew/opt/json-c/include",
            "-L/opt/homebrew/opt/glib/lib", "-lglib-2.0", "/opt/homebrew/opt/json-c/lib/libjson-c.a"]
    cc += ["-D_DARWIN_C_SOURCE"]
else:
    deps = shlex.split(subprocess.check_output(["pkg-config", "--cflags", "--libs", "glib-2.0", "json-c"], text=True))
san = ["-fsanitize=address,undefined", "-fno-sanitize-recover=all", "-fno-omit-frame-pointer"] if options.sanitize else []
probe = str(tests / "gui_native_catalog.c")
subprocess.run(cc + san + ["-DGUI_CATALOG_GTK", probe, "-o", str(out/"gtk")] + deps, check=True)
hosts = ["gtk"]
if not options.gtk_only and sys.platform == "darwin":
    hosts.append("swift")
    combined = out / "Catalog.swift"
    combined.write_text(swift.read_text()+"\n"+(tests/"gui_native_catalog.swift").read_text())
    subprocess.run(cc + ["-c", probe, "-o", str(out/"probe.o")], check=True)
    subprocess.run(["swiftc", "-parse-as-library", "-O", "-module-cache-path", str(options.module_cache or out/"swift-cache"),
                    "-I", str(mac/"CDesktop"), "-import-objc-header",
                    str(tests/"gui_native_catalog_probe.h"), str(combined), str(out/"probe.o"),
                    "-o", str(out/"swift"), "-Xcc", "-I"+str(root/"include")], check=True)

def fixture(n, wide):
    private = "PRIVATE_DO_NOT_PUBLISH"
    common = dict(endpoint="https://fixture.invalid/v1", protocolName="chat", authentication="none")
    provider = dict(common, id="p", name="供应商", routeID="route", keyEnvironment=private)
    models = [dict(common, id=f"m{i}", model=f"wire-{i}" + ("z"*145 if wide else ""),
                   name=f'模型 "{i}"', providerID="p" if i else "", maxOutput=256,
                   systemPrompt=private+("z"*58000 if i<3 else "")) for i in range(n)]
    project = dict(id="pr", name="项目", available=True, revision=1, policy="ask",
                   instructions=private, path="/"+private, bookmark=private)
    return dict(revision=1, models=models, providers=[provider], projects=[project])

def check_rows(folder, host, n, wide):
    raw = (folder/(host+".json")).read_bytes()
    value = json.loads(raw)
    expected = json.loads((folder/"cli.json").read_bytes())
    checks = dict(equals_cli=value==expected, legacy="providerID" not in value["models"][0],
                  count=len(value["models"])==n and value["models"][-1]["id"]==f"m{n-1}",
                  public=all(token not in raw for token in (b"PRIVATE_DO_NOT_PUBLISH",b"fixture.invalid",b"credential",b"endpoint",b"systemPrompt",b"bookmark")),
                  compact=b'": ' not in raw and b'}, {' not in raw, size=(len(raw)>131072)==wide)
    print(host, "input", (folder/"input.json").stat().st_size, "bytes", len(raw), checks)
    return all(checks.values())

failed = []
for n, wide, mcp in ((132,False,0),(1000,False,1),(1000,True,0),(3,False,1)):
    folder = out / (str(n)+("-wide" if wide else ""))
    folder.mkdir()
    data = fixture(n,wide)
    (folder/"input.json").write_text(json.dumps(data, ensure_ascii=False, separators=(",",":")))
    for host in hosts:
        modes = ["rows"]
        if n==3:
            modes += ["failure","refresh","repeated"]
            if host=="swift":
                modes += ["pending","cancel","changed"]
        for mode in modes:
            cmd = [str(out/host), "input.json", mode]
            if host=="gtk":
                cmd.append(str(mcp))
            elif mcp:
                cmd.append("--mcp-server")
            result = subprocess.run(cmd, cwd=folder, timeout=15, capture_output=True, text=True)
            label = (folder.name,host,mode)
            print(label, result.returncode, result.stdout.strip(), result.stderr[:360].strip())
            valid = mode!="rows" or check_rows(folder,host,n,wide)
            if not valid or result.returncode or "PASS " not in result.stdout:
                failed.append(label)
            sys.stdout.flush()
print("failures", failed)
sys.exit(int(bool(failed)))
