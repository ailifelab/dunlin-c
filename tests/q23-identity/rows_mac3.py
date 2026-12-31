"""从本轮逐组人工判定和原始执行记录生成总表。新版不得替换旧批次的历史判定。"""
import json
import sys
from pathlib import Path
sys.path.insert(0,str(Path(__file__).resolve().parent))
from lab import ROOT,OUT,record,relative,require,fingerprint


def load(path):
    return json.loads((OUT/path).read_text())


def rows():
    groups={}
    for name,count in (("mac3ui",25),("mac3cross",4),("mac3high",14),("sdk5a",5),("macsuites3",5)):
        run=load(name+"/run.json")
        tests=run.get("tests",run.get("scenarios"))
        require(run["stable"] and len(tests)==count and all(t["exit"]==0 and t.get("passed",True) for t in tests),name)
        if name=="macsuites3":
            require([t["passes"] for t in tests]==[5,9,9,16,14],"原套件未跑齐")
        groups[name]=run
    result=[]
    def entry(code,cli,gui,limits,ui,suites,extra="",status="pass"):
        paths=["mac3ui/"+key+".log" for key in ui.split()]
        paths+=["macsuites3/"+key+".stdout.log" for key in suites.split()]
        paths+=extra.split()
        sources=list(dict.fromkeys(p.split("/")[0] for p in paths if p.split("/")[0] in groups))
        for source in sources:
            paths.append(source+"/run.json")
            if "link" in groups[source]:paths.append(groups[source]["link"]+"/run.json")
        paths=list(dict.fromkeys(paths))
        require(all((OUT/p).is_file() and (OUT/p).stat().st_size>0 for p in paths),code+" 缺少证据")
        result.append(dict(id=code,cli=cli,gui=gui,status=status,evidence=[relative(OUT/p) for p in paths],limits=limits))

    entry("A01","identity-current 和 identity-list 按 2+1 翻页，返回已移除身份。切换后以旧身份读同名会话返回 69。",
          "离屏 IdentitiesSettings 和 WorkspaceStore 冷开逐项比对身份、成员、隐藏标志、当前人和 epoch。",
          "成员是预留字段，未涉及家庭路由。","identity legacy screen","identities","mac3ui/screen-IdentitiesSettings.png")
    entry("A02","identity-init/add/switch/remove/restore 与 Swift 交替修改同一目录。取消、陈旧代次和写租约冲突均保留原选择。",
          "createIdentity、identityRequest、switchIdentity、newChat 实调。受引用成员不可移除。三人同名聊天隔离，旧设置切换和重开依次读到 agent、full-access、request、agent，损坏设置不覆盖。",
          "只核合成目录与权限值，没有启动模型。","identity legacy corrupt","identities")
    entry("A03","身份移除和 purge 已验错名拒绝和精确确认。访客创建、改名、转正无终端均返回 64，身份目录读回 SDK 更改。",
          "实际身份管理、永久清理和转正后历史读回。独立 C 口在合成回调下创建两个同名访客，核改名撤销旧绑定、转正未确认、旧版本、重名和回滚。",
          "未进行系统管理员验证、Touch ID、密码或终端管理员成功操作。","identity guest guestbound","identities",
          "sdk5a/guests.log","unverified")
    entry("A04","普通 CLI 不允许以访客身份读 sessions。锁定后 identity-current、identity-list、sessions 和新增身份均被拒，目录文件未变。",
          "切换到绑定访客后普通句柄清空，guestRequest(nil) 两次只读乙的两条正文，无系统帧。冷开仍锁定，甲转正后读回甲的记录。",
          "普通 CLI 无访客对话入口。未验专用进程、真实发送、凭据链和系统认证退出。","guest guestbound","identities",
          "mac3ui/guestbound-GuestHistory-3.png sdk5a/guests.log","unverified")
    entry("A05","sessions 翻页 100、6、0，session、messages 和 session-search 核对正文、范围、归档、置顶和时间，含引用重复词仅命中 origin。",
          "find、index.source、openChat、loadMessages 实测原文跳转、序号、7 天筛选和异常索引。other 仍能显示引用，不能按正文命中。",
          "SDK5 另验引用序号不可直接读、相邻上下文不泄出。","lookup reference indexfault","workspace_plus",
          "sdk5a/search.log A05.md")
    entry("A06","session-add/rename/pin/unpin/archive/unarchive 双向读回。未绑定、错绑定和持锁返回 69。未结算归档返回 1，待决授权仍为 awaiting，归档位为 0。空闲目标反复更新不改其他授权和租约。",
          "newChat、updateChat、改名及归档实调。Swift 已持写租约后注入 awaiting、issued_once、active、revoking，四聊归档均拒，空闲聊成功。CLI 冷读与只读库逐列相符。",
          "合成待决与租约，未执行授权对应的工具。历史 mac2 启动恢复误改授权已复验。",
          "metadata active pendingarchive","workspace",
          "mac3cross/livearchive.log mac3cross/pendingarchive.log mac3high/pendingarchive.log mac3high/preserved.log mac3high/edits.log mac3high/invalidws.log sdk5a/gates.log mac2b/pendingarchive.log a09edges4/edits.log a09edges4/invalidws.log")
    entry("A07","draft、--stdin draft-save、draft-clear 验字节数、旧 etag 拒绝及并发冲突。附件队列与消息未变。",
          "restoreChatMetadata 冷读，editDraft 防抖后 CLI 读回含空行与 CRLF 的 33 字节，清空再读为 0。",
          "仅未发送草稿，未操作输入法。","draft","draft")
    entry("A08","session-edit 预览与确认核摘要、取消、同序号替换和重名拒绝。含附件场景 through=3，sent=false。",
          "canEditLatestMessage 拒绝首问和回答。editLatestMessage 保留已记工具结果，末问转为新草稿。附件留在源聊，原文和原稿不变。",
          "使用合成历史，未调用工具或发送问题。","branch rich","workspace_plus")
    entry("A09","普通 session-delete 和批量仍拒绝或排除已停调度。session-delete-stopped 单聊显式选记忆策略、预览后同终端二次确认。验证取消、身份和来源变化、未决、回滚及三种终态。Swift 改置顶后旧摘要返回 69，新摘要仅删目标。",
          "ChatCleanupView 离屏，生产预览和 deleteReviewedChats 实调。普通两种记忆策略读回。已停调度按普通确认、旧摘要、专门确认分别删 0、0、1。另从 Swift 冷开核 CLI 已移除目标，邻聊与文件保留。",
          "已归档的已停调度须先显式 session-unarchive 再预览。伪终端仅确认测试聊天删除，合成回执无模型动作。",
          "single protectedone stopped","workspace_plus",
          "mac3ui/stopped-StoppedSchedule.png mac3cross/crossstop.log mac3cross/stopped.log sdk5a/schedules.log "+
          " ".join("mac3high/"+n+".log" for n in "basic invalid pending newpending revisions identity memories combined explicit outcomes".split())+
          " originalred/basic.log stopfinal/archived.log")
    entry("A10","transcript-export/preview/restore 两端核 167 字节 JSON、两条可见正文及 SHA-256。文件、管道上限、重名、取消和竞态均已验。",
          "DataSettingsView 离屏。生产回调拒绝过期身份、符号链接、NUL、错误角色和超限文件。预览后替换文件仍恢复核对过的快照，新 ID 无重放。",
          "私有路径替代文件面板，未操作系统选取器。","archive screen","transcript","mac3ui/screen-DataSettingsView.png link10/Callbacks.swift")
    entry("A11","两端 Markdown 104 字节，session-migration 四态一致，清理队列及批量两次取消和确认删 3 聊。5 聊预览保护 3 项，归档未结算项同样受保护。",
          "批量生产回调只删 1 个空闲项，保留 3 个受保护和 1 个事务失败项。归档 3 项排除未决，同长草稿被替换后只删 1 项，未选聊天及缓存保留。",
          "使用隔离迁移副本，未打开 Finder。","archive migration protected protectedarchive queued batch batchreview","workspace_plus",
          "mac3ui/batchreview-ArchivedSubset.png sdk5a/changes.log")
    return result


if __name__=="__main__":
    current=OUT/"rows.json"
    saved=OUT/"rows-mac3.json"
    data=rows()
    if saved.exists():
        require(load(saved)==data and current.read_bytes()==saved.read_bytes(),"已有判定不同，请保留原批次")
    else:
        require(current.read_bytes()==(OUT/"rows-sdk4.json").read_bytes() and
                fingerprint(current)==load("verify2.json")["evidence"][relative(current)],"旧表尚未保留")
        record(saved,data)
        current.write_bytes(saved.read_bytes())
    print({r["id"]:r["status"] for r in data})
