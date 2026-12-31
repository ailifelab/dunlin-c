"""沿用已登记面板的点击断言，另测尚未登记和已有旧代次的登录。"""
import os
import shutil

import artifact
import renew
from verify_mac2 import work, verify

setup="""    let reference = account.state.credentialID!
    saveKimi(store, reference)"""
different="""    let replacing = ProcessInfo.processInfo.environment["Q23_OLD_BINDING"] == "yes"
    if replacing {
      saveKimi(store, account.state.credentialID!)
      renewal_seed(0, root.path, 1, 2)
      readState(account)
    }
    let reference = account.state.credentialID!
    let initialRevision: Int64 = replacing ? 1 : 0
    let originalProviders = store.providers
    check(store.configRevision==initialRevision && originalProviders.count==(replacing ? 1 : 0)
          && store.providers.first?.credentialID != reference, "panel login absent from saved model references")"""


if __name__=="__main__":
    verify()
    source=(work/"fix-renew-panel.swift").read_text()
    assert source.count(setup)==source.count("store.configRevision==1")==1
    assert source.count("store.loadConfiguration(store.handle!)!.providers==store.providers")==1
    expanded=source.replace(setup,different).replace("store.configRevision==1","store.configRevision==initialRevision")
    expanded=expanded.replace("store.loadConfiguration(store.handle!)!.providers==store.providers",
        "store.loadConfiguration(store.handle!)!.providers==originalProviders && store.providers==originalProviders && store.profiles.isEmpty && store.connectionTests.isEmpty")
    artifact.out=work/"panel-expanded"
    artifact.out.mkdir(exist_ok=True)
    artifact.binpath=artifact.out/"bin"
    artifact.binpath.mkdir(exist_ok=True)
    for name in ("fix-memory.o","fix-adapter.o"):
        shutil.copyfile(work/name,artifact.out/name)
    (artifact.out/"fix-renew-panel.swift").write_text(expanded)
    artifact.compile_swift(True)
    failed=[]
    for target in ("mac2","sdk3"):
        artifact.link(target,True)
        renew.binpath=artifact.binpath/target
        for mode in ("unsaved","rotated"):
            print("PANEL",target,mode,flush=True)
            os.environ["Q23_OLD_BINDING"]="yes" if mode=="rotated" else "no"
            if renew.execute("panel"):
                failed.append((target,mode))
    assert not failed,failed
    print("PASS both dynamic builds, unregistered and rotated UI actions")
