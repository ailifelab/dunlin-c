"""按原始场景回执和构建批次生成 mac2 独立结论，保护上一批内容。"""
from pathlib import Path
import sys,json
sys.path.insert(0,str(Path(__file__).resolve().parent))
from lab import OUT,ROOT,record,relative,require
rows=json.loads((OUT/"rows-mac1.json").read_text())
updates={
"A02":("pass",None,None,"独立合成身份，未启动真实模型。mac2 的最小设置和损坏文件保护均已复验。",[]),
"A03":("unverified","身份移除与 purge 错名拒绝和精确确认成功。访客改名、转正、创建无终端返回 64，身份列表核对 SDK 提交后的人和访客。","身份管理与旧数据永久删除实测。离线注入校验回调，调用正式 C 口建立两位同名访客，改名使旧绑定失效，转正验证未确认、旧版本、重名和事务回滚。切换到转正用户读回原聊天。","仅临时目录合成校验回调，未调用 macOS 管理员验证、Touch ID 或密码，也未用真实终端执行访客管理成功分支。",["mac2c/guestbound.log","sdk3a/guests.log"]),
"A04":("unverified","普通 CLI 以访客 ID 访问 sessions 失败，锁定后身份列表、当前身份、聊天访问均为 69。无普通 CLI 访客对话入口。","switchIdentity 进入实际绑定的合成访客，guestRequest(nil) 两次只读乙的两条正文，普通句柄清空，重启仍锁定。甲转正后只见甲，系统帧在访客视图不显示。","合成历史经正式绑定和读取。未派发模型、专用进程、真实会话发送、凭据链及系统认证退出。",["mac2c/guestbound.log","mac2c/guestbound-GuestHistory-3.png","sdk3a/guests.log"]),
"A05":("pass","sessions 翻页为 100、6、0。session、messages 和 session-search 核对筛选及正文，重复命中含引用时仅返回 origin。","find、index.source、openChat、loadMessages 实测原文、序号、7 天筛选和索引异常。包含引用时仅命中 origin，打开 other 仍显示 reference。","SDK3 单独验证引用序号不可直接读取、相邻上下文不泄出。未触碰检索产品。",["sdk3a/search.log","A05.md"]),
"A06":("fail","session-add/rename/pin/unpin/archive/unarchive 已双向回读。active、pending_operation、pending_arguments、sealed、parallel_reads 和未知状态拒绝。但带 awaiting 授权的空闲存档归档返回 0，授权变成 interrupted。","新建普通和项目空聊、改名及 updateChat 实测，active 未归档。已持写句柄的 SDK3 在待决授权时拒绝，不改存档。","mac2 新发现 CLI 启动恢复先改变待决授权。详见 GAP.md。","mac2b/pendingarchive.log sdk3a/gates.log GAP.md".split()),
"A09":("fail","普通 session-delete 两种记忆策略、摘要、取消、过期、回滚和提交均验证。匹配已停止调度的单聊仍明确拒绝，提示转到 Copilot。","ChatCleanupView 离屏显示。普通聊天两种策略已验证。已停调度以真实预览和生产删除回调核对，批量排除，普通确认及旧摘要各删 0，重新显式核对后删 1。","mac2 缺单聊已停调度的等价命令。离线合成调度回执与运行互斥实测，无模型或系统操作。",["mac2c/stopped.log","mac2c/stopped-StoppedSchedule.png","sdk3a/schedules.log","GAP.md"]),
"A10":("pass",None,None,"使用 mac2 正式回调代码，只把系统模态输入换为私有测试路径。",["link7/Callbacks.swift"]),
"A11":("pass","两端 Markdown 104 字节，session-migration 四态一致，队列对照，批量两次取消及确认删除 3 聊。5 聊预览保护 3 项，已归档 pending_operation 同样受保护。","实际批量回调只删除 1 个空闲项，保留 3 个受保护项和事务失败项。归档选择 3 项中预览排除未决项，同长草稿替换后仅删除 1 项，未选项及缓存保留。","预览和提交均调用生产业务逻辑。磁盘副本为合成输入，Finder 未打开。",["mac2c/batchreview.log","mac2c/batchreview-ArchivedSubset.png","sdk3a/changes.log","mac2a/batch.log"])
}
for r in rows:
    paths=[str(Path(p).relative_to(OUT.relative_to(ROOT))).replace("window3/","mac2a/").replace("macsuites1/","macsuites2/").replace("queue1/","mac2a/").replace("link5/","link7/").replace("link2/","link7/") for p in r["evidence"]]
    if r["id"] in updates:
        status,cli,gui,limits,extra=updates[r["id"]]
        r.update(status=status,cli=cli or r["cli"],gui=gui or r["gui"],limits=limits)
        paths+=extra
    for group in ("mac2b","mac2c","sdk3a"):
        if any(path.startswith(group+"/") for path in paths):
            paths.extend([group+"/run.json"])
            if group!="sdk3a":paths.append(("link8" if group=="mac2b" else "link9")+"/run.json")
    r["evidence"]=list(dict.fromkeys(relative(OUT/p) for p in paths))
    require(all((ROOT/p).is_file() for p in r["evidence"]),r["id"]+" 证据缺失")
require((OUT/"rows.json").read_bytes()==(OUT/"rows-mac1.json").read_bytes(),"原批次摘要不匹配")
record(OUT/"rows-mac2.json",rows)
(OUT/"rows.json").write_bytes((OUT/"rows-mac2.json").read_bytes())
