"""重复初始化真实主题，核对持久 JSON 与当前 Command 展示回执。"""
from contextlib import closing
from hashlib import sha256
import json
from pathlib import Path
import sqlite3
import sys

sys.path.insert(0, str(Path(__file__).resolve().parent))
import mac3
mac3.host.check=mac3.pin

# 原用例先独立走完，包括取消、陈旧摘要、停用回退与真实写入。下方在新身份复核原始字节。
import theme_case as publisher
e,p,wb=publisher.e,publisher.p,publisher.wb


def raw_readback(directory,ref):
    # 只在宿主关停后以只读连接取已发布记录，不预设展示值，不输出 CSS。
    path=(directory/"conversations.sqlite").as_uri()+"?mode=ro"
    with closing(sqlite3.connect(path,uri=True)) as db:
        db.execute("PRAGMA query_only=1")
        rows=db.execute("SELECT value FROM extension_presentations WHERE source=? AND package=?"
                        " AND version=? AND digest=?",ref).fetchall()
        assert db.total_changes==0 and len(rows)==1
    wire=rows[0][0].encode()
    value=json.loads(wire)
    summary=p.run(directory,"plugin-presentation",*ref)["presentation"]
    assert summary["published"] and summary["hash"]==sha256(wire).hexdigest()
    assert summary["glow"]==value["glow"] and summary["glass"]==value["glass"]
    print("SAVED",summary["hash"],"keys",list(value),"glass",list(value["glass"]))
    for key in ("global","selected"):
        css=value[key+"CSS"].encode()
        assert len(css)==summary[key+"Bytes"] and key+"CSS" not in summary
        print("CSS",key,len(css),sha256(css).hexdigest())
    print("SORTED",sha256(json.dumps(value,sort_keys=True,ensure_ascii=False,separators=(",",":")).encode()).hexdigest())
    return wire,value,summary


with e.identity() as root:
    ref=publisher.install(root)
    assert p.confirm(root,"plugin-enable",*ref,*wb.host)["activationVerified"]
    samples=[]
    # JSON 字典没有固定键序。同一身份至少实测两次，最多五次，检查重开后是否发生变化。
    for turn in range(5):
        page,live=e.dsh(root,e.step("theme-web"),e.step("theme-read"))
        assert page["publisher"] and page["writes"]>=1 and not page["errors"]
        assert "extensions.presentation.write=ok" in page["trace"]
        projected,=json.loads(live["value"])
        wire,value,summary=raw_readback(root,ref)
        assert value=={k:v for k,v in projected.items() if k not in ("owner","preferences")}
        samples.append((wire,value,summary))
        assert samples[0][1]==value
        if samples[0][0]!=wire:
            break
    print("PAGES",len(samples))
    (a,b,c),(d,f,g)=samples[0],samples[-1]
    assert b==f and (a==d)==(c["hash"]==g["hash"])
    print("TWO ACTUAL PAGES same values",b==f,"same serialized bytes",a==d)
    if a!=d:
        assert list(b)!=list(f) or list(b["glass"])!=list(f["glass"])
        wb.invoke(root,ref,"plugin-presentation-set",c["hash"],body={"glow":not g["glow"]},choices=(),code=1)
        assert raw_readback(root,ref)==samples[-1]
        print("PASS 实际重新发布改变键序后，旧摘要未获写入")
    assert not p.confirm(root,"plugin-disable",*ref[:3])["plugin"]["enabled"]
    assert json.loads(e.one(root,"theme-read")["value"])==[]
    print("PASS 两次页面原始值、CSS、只读原字节和 Command 摘要一致，停用后无投影")
