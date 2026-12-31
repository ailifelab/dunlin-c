"""真实包仅测试拒绝；同源 CLI 的确认后路径只用离线传输夹具。"""
import ast, hashlib, json, os, pty, select, subprocess, sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
import cli_desktop_pricing as q
m = q.m
base = Path(sys.argv[3])
root = base / "signed" / "root"
root.parent.mkdir()
before = q.seed(root)
for name, rev, code in [("wrong",2,1), ("unknown",2,1), ("saved",1,69), ("saved",2,1)]:
    a,b = pty.openpty()
    try:
        with subprocess.Popen(m.command(root,(q.REFRESH,name),rev),cwd=root.parent,stdin=b,stderr=b,stdout=subprocess.PIPE) as proc:
            if (name,rev)==("saved",2):
                prompt = b""
                while b"[y/N]" not in prompt:
                    assert a in select.select([a,proc.stdout],[],[],10)[0]
                    prompt += os.read(a,4096)
                assert b"GET https://models.dev/api.json without credentials" in prompt
                os.write(a,b"n\n")
            output = proc.communicate(timeout=10)[0]
            result=m.checked(proc,output,b"",code,q.REFRESH)
            if (name,rev)!=("saved",2):
                assert not select.select([a],[],[],0)[0]
            print("PASS 包内刷新", name,rev,code,result["text"])
    finally:
        os.close(a);os.close(b)
assert before==m.registry(root) and not m.call(root,"profile-pricing","saved")["available"]
# 复用原测试的闭合 HTTP 夹具与价格解析宿主，不执行原编译脚本。
src=ast.parse(Path(q.__file__).read_text())
link=next(n for n in src.body if isinstance(n,ast.FunctionDef) and n.name=="link")
fake=next(n.value for n in ast.walk(link) if isinstance(n,ast.Constant) and isinstance(n.value,str) and "ah_status fixture_fetch" in n.value)
host=next(n.value for n in ast.walk(link) if isinstance(n,ast.Constant) and isinstance(n.value,str) and "@main struct Host" in n.value)
(base/"fetch.c").write_text(fake)
(base/"Host.swift").write_text(host)
def run(args):
    print("RUN",*args)
    subprocess.run(args,check=True)
d=Path("build/desktop/xcode-Debug")
obj=d/"dunlin-command/src"
n=Path("build/native-deps/macos26")
media=Path("build/native-deps/media-current")
p=Path("dunlin-copilot/macos/Sources/DunlinApp/Providers")
libs=[d/f"libdunlin{x}.a" for x in ("","-kernel","-desktop")]+[n/"lib/libjson-c.a",media/"lib/libcurl.a",n/"lib/libssl.a",n/"lib/libcrypto.a"]
objects=[obj/(x+".o") for x in ("main","desktop_owner","desktop_owner_macos","input","policy","view")]+[d/"modules/terminal_display/display.o"]
for path in objects+libs:
    print(hashlib.file_digest(path.open("rb"),"sha256").hexdigest(),path)
flags=["clang","-std=c11","-mmacosx-version-min=26.0","-D_DARWIN_C_SOURCE","-DDUNLIN_CLI_DESKTOP_SDK","-I.","-Iinclude","-I"+str(n/"include"),"-I"+str(media/"include")]
run(flags+["-Dah_https_fetch=fixture_fetch","-c","dunlin-command/src/desktop_providers.c","-o",base/"provider.o"])
frameworks=sum([["-framework",f] for f in "LocalAuthentication Foundation SystemConfiguration Security CoreFoundation CoreServices ImageIO CoreGraphics".split()],[])
m.cli=str(base/"fixture-cli")
run(flags+[base/"fetch.c",base/"provider.o",*objects,*libs,*frameworks,"-ledit","-lsqlite3","-lxml2","-liconv","-lz","-lm","-o",m.cli])
run(["swiftc",p/"PublicModelPricing.swift",p/"ReferencePriceNumber.swift",base/"Host.swift","-o",base/"swift-price"])
for path in [Path(m.cli),base/"swift-price",base/"Host.swift",base/"fetch.c"]:
    print(hashlib.sha256(path.read_bytes()).hexdigest(),path)
q.check(base/"root")
