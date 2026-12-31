"""只在隔离宿主中重定向 DeepSeek 授权回调，旧宿主和旧文件均保留。"""
from pathlib import Path
import subprocess

from hosts import audit, build, cc, deps, fingerprint, flags, here, main, out, root, run, tools
from swift import app, providers
from verify_mac2 import verify


def injected(label,path,role):
    obj = out/(label+".o")
    fingerprint(path)
    run(cc+flags+["-include",here/"pipe_local.h","-DVAULT_SOCKET=vault_"+role,"-c",path,"-o",obj])
    symbols = subprocess.check_output([tools/"nm","-gu",obj],text=True)
    expected = "_vault_"+role
    assert expected in symbols
    blocked = {"_socket","_connect","_bind","_listen","_getsockname","_accept","_recv","_send","_curl_easy_perform"}
    assert not blocked.intersection(s.split("$")[0] for s in symbols.splitlines())
    print("PASS no callback socket or real HTTP imports",label,sorted(s for s in symbols.splitlines() if "_vault_" in s))
    return obj


if __name__=="__main__":
    verify()
    dest=out/"pipe/bin"
    dest.mkdir(exist_ok=True,parents=True)
    fingerprint(here/"pipe_local.h")
    local=build("pipe-host",here/"pipe_local.c")
    deep=injected("pipe-deep","modules/deepseek_account/account.c","listener")
    catalog=injected("pipe-catalog","tests/q22-secrets/catalog.c","sender")
    memory=injected("pipe-memory",here/"memory.c","sender")
    fixture=dest/"dunlin-accounts-fixture"
    shared=[deep,local,*deps]
    run(cc+main+[out/"fake-vault.o",out/"account-providers.o",catalog,*shared,"-o",fixture])
    audit(fixture)
    files=[providers/(name+".swift") for name in ("ModelDeploymentConfirmation","ModelCapabilityRecord",
           "ModelContextBudget","PublicModelPricing","ReferencePriceNumber")]
    logic=dest/"logic"
    fingerprint(out/"Logic.swift")
    run([tools/"swiftc","-swift-version","5","-parse-as-library","-module-cache-path",out/"swift",
         "-import-objc-header",here/"bridge.h","-I",app.parent/"CDesktop","-I",root/"include",
         out/"Logic.swift",*files,memory,*shared,"-o",logic])
    audit(logic)
