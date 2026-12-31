"""只在当前 Mac 的私有目录中运行。被测命令始终保留在原签名包内。"""
from contextlib import contextmanager
from pathlib import Path
import datetime
import hashlib
import json
import os
import platform
import re
import resource
import subprocess
import sys
import tempfile

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[1]
OUT = ROOT / "reports/q23/identity"
WORK = OUT / ".work"
SRC = ROOT / "dunlin-copilot/macos/Sources"
APP = SRC/"DunlinApp"
from os import getuid
from pwd import getpwuid
BUNDLE = (Path(getpwuid(getuid()).pw_dir) / "Library/Developer/Xcode/DerivedData/DunlinCopilot-gavzkqymwvtxlgekbndwqoaqdeya/Build/Products/Debug/Dunlin Copilot.app")
BIN = BUNDLE/"Contents/MacOS"
CLI = BIN/"dunlin"
LIB = ROOT/"build/q22-h/libdunlin-test.dylib"
DEV = Path("/Applications/Xcode.app/Contents/Developer")
TOOL = DEV/"Toolchains/XcodeDefault.xctoolchain/usr/bin"
SWIFT = TOOL/"swiftc"
TARGETS=[CLI,BIN/"Dunlin Copilot",BIN/"Dunlin Copilot.debug.dylib",
         BUNDLE/"Contents/Helpers/Dunlin Command.app/Contents/MacOS/dunlin",LIB]


def require(ok, message):
    if not ok:
        raise ValueError(message)


def digest(value):
    return hashlib.sha256(value).hexdigest()


def fingerprint(p):
    with p.open("rb") as f:
        return hashlib.file_digest(f,"sha256").hexdigest()


def relative(p):
    return str(p.relative_to(ROOT)) if p.is_relative_to(ROOT) else str(p)


def stamp():
    return datetime.datetime.now(datetime.timezone.utc).isoformat(timespec="seconds")


def record(path,value):
    require(path.is_relative_to(OUT) and path.parent.resolve()==path.parent,"输出范围")
    with path.open("x") as stream:
        if isinstance(value,str):
            stream.write(value)
        else:
            json.dump(value,stream,ensure_ascii=False,sort_keys=True,indent=2)
            stream.write("\n")


def hashes(inputs):
    return {relative(f):fingerprint(f) for f in sorted(set(inputs))}


def batch(tag):
    require(sys.platform=="darwin" and platform.machine()=="arm64" and sys.flags.optimize==0,"仅 Mac ARM64 且保留断言")
    os.umask(0o077)
    resource.setrlimit(resource.RLIMIT_CORE,(0,0))
    require(re.fullmatch("[a-z][a-z0-9_-]{0,28}",tag) and OUT.resolve()==OUT and WORK.resolve()==WORK,"批次路径有误")
    WORK.mkdir(exist_ok=True,mode=0o700)
    folder=OUT/tag
    folder.mkdir(mode=0o700)
    return folder


@contextmanager
def private(prefix):
    with tempfile.TemporaryDirectory(dir=WORK,prefix=prefix+"-") as d:
        path=Path(d)
        env=dict(PATH=f"{TOOL}:/usr/bin:/bin:/usr/sbin:/sbin",LANG="en_US.UTF-8",TZ="UTC",
                 DEVELOPER_DIR=str(DEV),SDKROOT=str(DEV/"Platforms/MacOSX.platform/Developer/SDKs/MacOSX.sdk"),
                 PYTHONDONTWRITEBYTECODE="1",PYTHONUNBUFFERED="1")
        for name in ("HOME","TMPDIR","XDG_CONFIG_HOME","XDG_DATA_HOME","XDG_STATE_HOME","XDG_CACHE_HOME","XDG_RUNTIME_DIR"):
            (path/name).mkdir(mode=0o700)
            env[name]=str(path/name)
        env["CFFIXED_USER_HOME"]=env["HOME"]
        env["TMPDIR"]+="/"
        yield path,env


def metadata(inputs):
    return dict(start=stamp(),argv=sys.argv,system=platform.platform(),python=sys.version,
                inputs=hashes(TARGETS+inputs+[HERE/"lab.py"]))


def close(folder,log):
    log.update(end=stamp(),stable=all((ROOT/name).is_file() and fingerprint(ROOT/name)==value
                  for name,value in log["inputs"].items()))
    record(folder/"run.json",log)
    require(log["stable"],"采集期间输入有变，须另起批次")
