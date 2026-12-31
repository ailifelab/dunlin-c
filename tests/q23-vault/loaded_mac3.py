"""同路径升级后，直接核对本组 Swift 进程实际加载的映像和 UUID。"""
import os
from pathlib import Path
import re
import subprocess
import tempfile

from verify_mac3 import debug, sdk, digest, verify, work


def images(label,library):
    case=work/"bin"/label/"renew"
    tools=Path(os.environ["DEVELOPER_DIR"])/"Toolchains/XcodeDefault.xctoolchain/usr/bin"
    dump=subprocess.check_output([tools/"otool","-l",library],text=True)
    uuids=re.findall(r"^\s*uuid ([0-9A-Fa-f-]{36})$",dump,re.M)
    assert uuids
    print("IN PROCESS",label,"host",digest(case),"library",digest(library),"Mach-O",uuids)
    with tempfile.TemporaryDirectory(dir=work/"tmp",prefix="dl-accounts-dyld-") as path:
        directory=Path(path)/"profiles"
        directory.mkdir(mode=0o700)
        env=dict(os.environ,HOME=path,CFFIXED_USER_HOME=path,TMPDIR=path+"/",XDG_CONFIG_HOME=path,
                 XDG_CACHE_HOME=path,XDG_DATA_HOME=path,XDG_STATE_HOME=path,DYLD_PRINT_LIBRARIES="1")
        proc=subprocess.run([case,"extra-rebind"],cwd=path,env=env,input=b"",capture_output=True,timeout=30)
        assert proc.returncode==0,proc.returncode
        assert b"PASS explicit production panel save" in proc.stdout and b"PASS no model or connection test" in proc.stdout
        output=proc.stderr.decode(errors="replace")
        # 仅存被测映像行。系统与宿主其余依赖路径不进入报告。
        matches=[s for s in output.splitlines() if s.endswith(str(library))]
        assert len(matches)==1,("images",len(matches))
        assert any(uuid.upper() in matches[0].upper() for uuid in uuids)
        assert str(debug if library==sdk else sdk) not in output
        print(matches[0])
        print("PASS",label,"loaded pinned Mach-O, renewal before rebind, old permission revoked")


if __name__=="__main__":
    verify()
    images("mac3",debug)
    images("sdk5",sdk)
