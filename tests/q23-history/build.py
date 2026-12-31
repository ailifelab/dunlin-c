"""只链接独立 Swift 测试宿主。禁止在 DerivedData 或共享构建树写入产物。"""
from suite import *
tag = sys.argv[1]
assert tag.isascii() and tag.isalnum()
target = work/tag
out = report/tag
target.mkdir(mode=0o700)
out.mkdir(mode=0o700)
assert target.resolve() == target and out.resolve() == out
swift = Path(os.environ["DEVELOPER_DIR"])/"Toolchains/XcodeDefault.xctoolchain/usr/bin/swiftc"
sources = root/"dunlin-copilot/macos/Sources"
product = sources / "DunlinApp"
inputs = [*pins, *sorted(tests.glob("*.swift")), tests/"build.py", tests/"suite.py", sources/"CDesktop/module.modulemap",
          app.parent/"Dunlin_Copilot.swiftmodule/arm64-apple-macos.swiftmodule", dylib, cli, helper, sdk,
          *sorted(product.rglob("*.swift")), *sorted((root/"include/dunlin").rglob("*.h"))]
cmd = [str(swift), "-parse-as-library", "-swift-version", "5", "-warnings-as-errors",
       "-module-cache-path", str(work/"modules"), "-I", str(app.parent), "-I", str(sources/"CDesktop"),
       "-I", "include", str(dylib), "-Xlinker", "-rpath", "-Xlinker", str(dylib.parent),
       *map(str, sorted(tests.glob("*.swift"))), "-o", str(target/"host")]
before = {relative(p):sha(p) for p in inputs}
if package=="mac3":
    for src in (*tests.glob("*.swift"),tests/"build.py",tests/"suite.py"):
        with (out/src.name).open("xb") as saved:saved.write(src.read_bytes())
record(out/"inputs.json", dict(inputs=before, started=now(), command=shlex.join(cmd)))
with (out/"build.log").open("xb") as f:
    subprocess.run([swift, "--version"], stdout=f, stderr=subprocess.STDOUT, check=True)
    status = subprocess.run(cmd, stdout=f, stderr=subprocess.STDOUT, timeout=120).returncode
    if not status:
        subprocess.run([swift.parent/"otool", "-L", target/"host"], stdout=f, stderr=subprocess.STDOUT,check=True)
drift = [relative(p) for p in inputs if before[relative(p)] != sha(p)]
record(out/"result.json", dict(observed_at=now(), exit_code=status, drift=drift,
       host=sha(target/"host") if not status else None))
print((out/"build.log").read_text()[:1800])
assert not status and not drift
