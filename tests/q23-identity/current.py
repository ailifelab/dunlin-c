"""仅定位主线发布就绪的新产物，复用旧批脚本时也把 SDK 切到指定新版本。"""
from pathlib import Path
import sys
sys.path.insert(0,str(Path(__file__).resolve().parent))
import lab
from lab import ROOT, HERE, OUT, BUNDLE, BIN, require, fingerprint

MAC=ROOT/"reports/q23/lead/mac3.ready"
SDK=MAC.with_name("sdk5.ready")
LIB=ROOT/"build/q23-e/libdunlin-test.dylib"
MOD=BUNDLE.parent/"Dunlin_Copilot.swiftmodule/arm64-apple-macos.swiftmodule"
DEBUG=BIN/"Dunlin Copilot.debug.dylib"
TESTS=ROOT/"tests"


def ready(sdk=True):
    require(MAC.is_file(),"主线尚未发出 mac3.ready")
    for artifact in [lab.CLI,BIN/"Dunlin Copilot",DEBUG,lab.TARGETS[3]]:
        require(fingerprint(artifact) in MAC.read_text(),"Xcode 产物已变化")
    if sdk:
        require(SDK.is_file() and LIB.is_file(),"主线尚未发出 sdk5.ready")
        require(fingerprint(LIB) in SDK.read_text(),"测试 SDK 已变化")
    lab.LIB=LIB
    lab.TARGETS=[lab.CLI,BIN/"Dunlin Copilot",DEBUG,lab.TARGETS[3],MAC,MOD,MAC.with_name("mac3-before.json"),
                 MAC.with_name("mac3-after.json")]+([LIB,SDK] if sdk else [])


if __name__=="__main__":
    ready()
    import suites
    require(suites.LIB==LIB,"须使用新测试库")
    suites.test(sys.argv[1])
