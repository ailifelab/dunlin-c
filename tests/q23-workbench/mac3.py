"""按主线 mac3 与 sdk5 的只读指纹运行上一批业务，保留旧入口和断言。"""
import json
import runpy
import sys
from pathlib import Path

sys.path.insert(0,str(Path(__file__).resolve().parent))
import mac2 as host

host.sdk=host.repo/"build/q23-e/libdunlin-test.dylib"


def pin():
    expected={host.cmd,host.debug,host.sdk,host.contents/"MacOS/Dunlin Copilot",
              host.contents/"Helpers/Dunlin Command.app/Contents/MacOS/dunlin"}
    for filename,base in (("mac3.ready",host.contents),("sdk5.ready",host.repo)):
        manifest=(host.lead/filename).read_text()
        for line in manifest.splitlines():
            digest,sep,key=line.partition("  ")
            if not sep:
                continue
            path=base/key
            assert path in expected and host.digest(path)==digest,path
            expected.remove(path)
            print("PIN",digest,key)
    assert not expected,expected
    before,after=[json.loads((host.lead/("mac3-"+name+".json")).read_bytes()) for name in ("before","after")]
    changes=sorted(key for key in set(before)|set(after) if before.get(key)!=after.get(key))
    assert changes==["tests/q23-timeout/progress_audit.py"] and changes[0] not in before,changes
    print("DELTA",changes)
    files=[host.repo/key for key in ("desktop/extension_switches.inc","desktop/extensions.c",
           "dunlin-command/src/desktop_plugins.inc","dunlin-command/src/desktop_providers.c")]
    swift=host.repo/"dunlin-copilot/macos/Sources/DunlinApp"
    files.extend(sorted((swift/"Extensions").glob("*.swift")))
    files.extend(swift/path for path in ("Providers/DiscoveryView.swift","Providers/Models.swift",
                 "Workspace/WorkspaceStore.swift","Agent/GrantStore.swift","Agent/TrajectoryView.swift",
                 "App/NavigationControls.swift"))
    for file in files:
        key=str(file.relative_to(host.repo))
        assert host.digest(file)==before[key]==after[key],key
        print("SOURCE",after[key],key)
    print("PASS",len(files),"mac3 inputs",flush=True)


def main():
    # 旧用例沿用宿主模块的校验入口。新批次的包和库都按各自 ready 核验，不混用旧 SDK。
    host.check=pin
    name=sys.argv[1]
    entries={"node":"node_recovery.py","native":"native_supported.py",
             "theme-build":"theme_build.py","theme":"theme_case.py"}
    if name in entries:
        runpy.run_path(str(host.t/entries[name]),run_name="__main__")
        return
    pin()
    if name=="build":
        host.build()
    elif name=="host":
        host.run(sys.argv[2:])
    elif name=="sdk":
        # 独立库宿主和输入端都用 sdk5，另行验证正式 C 接口。
        sys.argv=[str(host.t/"exercise.py"),str(host.cmd),str(host.sdk),*sys.argv[2:]]
        import exercise
        exercise.main()
    else:
        assert name=="pin"


if __name__=="__main__":
    main()
