"""只经导入、检查和启停正式入口核对非来宾检查，不给数据库预置故障。"""
from pathlib import Path
import sys
sys.path.insert(0,str(Path(__file__).resolve().parent))
import mac2
mac2.check()
sys.argv=[__file__,str(mac2.cmd),str(mac2.debug)]
import exercise as e
p=e.p
e.exe=mac2.target
with e.identity() as root:
    print("HOST",mac2.digest(e.exe))
    path=p.package(root.parent,"mac2-native-review")
    item,=p.run(root,"plugin-import",path)["plugins"]
    ref=p.bound(item)
    assert not item["enabled"] and not p.info(item)["quarantined"]
    print("REF",ref)
    result=e.one(root,"fault",operation="recover")
    assert not result["error"] and result["checked"] and not result["active"] and not result["isolated"],result
    assert "extensions.recover=ok" in result["trace"] and "extensions.bind=ok" not in result["trace"]
    assert not e.listed(root)[0]["enabled"]
    print("PASS 未隔离原生主题在 Swift 恢复检查成功，未执行插件，重开保持停用")
    p.run(root,"plugin-recover",*ref,answers=["no"],code=1)
    assert not e.listed(root)[0]["enabled"]
    assert not p.confirm(root,"plugin-recover",*ref)["plugin"]["enabled"]
    state=e.one(root,"list")["items"][0]
    assert not state["active"] and not state["enabled"] and not state["quarantined"]
    enabled=e.one(root,"bind",enable=True)
    assert enabled["items"][0]["active"] and e.listed(root)[0]["enabled"]
    assert not p.confirm(root,"plugin-disable",*ref[:3])["plugin"]["enabled"]
    assert not p.run(root,"plugin-faults")["faults"]
    print("PASS 原生主题 Command 取消与检查、Swift 查看后单独启用、CLI 再停用，故障历史未新增")
