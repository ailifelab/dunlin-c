# -*- coding: utf-8 -*-
# Design artifact drawing only. No application implementation.
def diagram(slug,title,sub,rows):
 s=board(slug,title,sub)
 for i,(name,body) in enumerate(rows):
  x=76+(i%2)*634;y=144+(i//2)*242
  s.card(x,y,606,212,name,body)
  if i%2==0:s.route([(x+606,y+106),(x+632,y+106)])
 s.save()

s=board('00-architecture','软件架构 / C 核心服务，原生界面与多语言扩展','V3 · 共享能力仅面向 macOS / Linux / Windows；本轮全部为设计，未开始应用开发。')
for x,t,ls in [(76,'客户端与设备输入',['macOS：SwiftUI / AppKit / WKWebView','桌面身份切换；设备端人脸 / 声纹输入']), (504,'统一 C 服务入口',['版本化 ABI / IPC · IdentityContext','runID / epoch / scope / 能力检查']), (932,'平台端口',['文件 / 进程 / 凭据 / 提权 / 音视频','macOS / Linux / Windows 分别实现'])]:s.card(x,142,404,143,t,ls)
s.route([(480,213),(502,213)]);s.route([(908,213),(930,213)]);s.route([(706,285),(706,323)])
s.card(76,323,1260,117,'C Desktop Agent Services · 可嵌套插件，脱离 UI 运行',['Conversation / Context / Identity / GraphStore / Memory / RAG / SkillRegistry / CatalogRegistry','AgentSupervisor + ProjectCoordination + ToolBroker + GrantBroker + MediaSession；微内核保留 Scope / Service / Event'])
for x,t,ls in [(76,'一致的事实与关系',['GraphStore：人物 / 项目 / 来源 / 版本','事务事实库 + 索引 + BlobStore','模型历史、执行凭据是可恢复真源']), (504,'Agent 与工具执行',['父子任务树 + 跨聊天消息与任务板','项目编辑 / 命令 / 冲突 / 授权租约','同一套持久准入与副作用屏障']), (932,'记忆与知识检索',['身份范围 → 全文 / 向量 → 图扩展','来源与版本校验 → 排序 → 引用','偏好、印象、文档和技能分工'])]:
 s.card(x,481,404,170,t,ls);s.route([(x+202,440),(x+202,479)])
for x,t,ls in [(76,'Node / TypeScript Host',['固定 DSH / Cordis 后端兼容','主题 tokens / React 兼容容器','不替代 C 的会话与权限权威']), (504,'Python Worker Host',['独立进程 · stdio / 本地 IPC','JSON 控制 + 文件 / Arrow 数据面','逐包协议适配，非任意包即插即用']), (932,'AI 与媒体适配器',['文本协议 / Realtime / ASR / TTS','语音、视频能力独立协商','转录与关键帧可回看'])]:
 s.card(x,704,404,171,t,ls);s.route([(x+202,651),(x+202,702)])
s.save()

s=board('01-use-cases','软件用例 / 从个人工作台到家庭共享 Agent','实线为基础产品范围；扩展、家庭识别、通话分阶段交付。所有能力本轮均未实现。')
s.rect(273,138,898,742,'#FFFFFF',14,'#DDE3EB')
actor2(139,304,'桌面使用者');actor2(139,683,'家庭成员 / 设备');actor2(1288,298,'AI / 工具服务');actor2(1288,679,'商店 / 扩展作者')
for i,(t,b) in enumerate([('聊天与项目操作','模型切换 / 修改文件 / 执行命令'),('管理身份与授权','个人空间 / 家庭共享 / 到期与撤销'),('知识与记忆','文档 RAG / 有来源的个人印象'),('配置 Skills 与插件','全局 / 项目 / 对话 / 版本回退'),('协作与子 Agent','任务委派 / 消息 / 文件冲突'),('通话与回看','独立语音 / 视频 / 转录 / 关键帧')]):
 x=510 if i%2==0 else 950;y=259+(i//2)*240
 oval(x,y,t,b,i>=2);s.line_(164,351 if i<2 else 730,x-183,y,'#C3CDDA','6 5' if i>=2 else None)
s.line_(1133,259,1262,346,'#C3CDDA');s.line_(1133,499,1262,725,'#C3CDDA');s.save()

diagram('03-components','目录与组件 / UI、C 服务、平台和语言宿主分离','目录是实施提案；复杂 Agent 服务构建范围固定为三个桌面平台，不要求 ESP32。',[
 ('macos/ · 原生客户端',['Features：Chat / Projects / Identity / Calls','Settings：Models / Skills / Stores / Grants','Packages：RuntimeBridge / UI / PluginSurface','AppKit 输入；SwiftUI 页面；媒体平台适配']),
 ('C 服务与插件 · 共享底层',['runtime：标准会话 / 上下文 / 身份契约','plugins：Graph / Memory / RAG / Skills / Grants','plugins：Supervisor / Coordination / Media','kernel：Scope / Service / Event 基础保持精简']),
 ('platform/ · 三平台适配',['macOS：Keychain / XPC / AVFoundation','Linux：Secret Service / polkit / 媒体适配','Windows：Credential Manager / Pipe / UAC','具体可用权限与沙箱能力逐平台验收']),
 ('extensions/ · 语言兼容',['node-host：固定 Cordis / DSH 版本适配','python-host：独立 worker / SDK / 协议桥','web-capsule：固定 React / store / slots','兼容清单按包、版本、平台记录缺口']),
 ('storage/ · 图语义与索引接口',['GraphStore / ConversationStore 共享事务','BlobStore：附件、帧、可选录音的引用','FTS / VectorIndex：可重建派生检索','底层引擎需确认，不向 UI 暴露 SQL/Cypher']),
 ('基础验收与可观测性',['协议契约 / 故障注入 / 崩溃恢复','三平台权限 / 进程 / 媒体集成测试','身份隔离 / 删除级联 / 并发冲突','诊断包默认脱敏；此轮仅检查设计稿'])])

diagram('05-household-memory','身份路由 / 越用越懂你们','浏览器式身份切换可用于所有桌面平台；多人同空间是共享模式候选，不等于开放个人资料。',[
 ('1 · 身份输入',['桌面：显式选择个人 / 家庭身份','设备端：人脸 / 声纹 / 已绑定通道候选','传感器置信度、时间和空间窗口是证据','未知 / 冲突 / 访客不强行归属个人']),
 ('2 · C IdentityRouter',['显式选择优先；已确认绑定可路由','同空间多人 → 家庭共享候选会话','进入共享时换上下文 epoch / 停旧采集','共享会话只读取获准共享的信息']),
 ('3 · 关系图与证据',['Person → memberOf → Household','Evidence → saidBy / about → Person','Memory → derivedFrom → Evidence','speaker ≠ subject；推断不回流为事实']),
 ('4 · 授权与检索',['私有 / 家庭 / 项目范围明确分开','先可见集合，再全文 / 向量 / 图扩展','家庭会话不读取成员私人历史','未知身份只用访客或共享最小范围']),
 ('5 · 切换与持续活动',['冻结新准入；旧任务安全停止或隔离','清旧私有视图 / 媒体 / 插件容器','前一用户的授权不能随身份转移','允许进入的聊天重新检查 participants']),
 ('6 · 纠正与忘记',['本人可查证据、改偏好、删除来源','撤销向量 / 摘要 / 派生印象 / 缓存','抑制标记防止从相同旧来源重新学习','群体偏好与个人偏好分别保存'])])

diagram('09-graph-rag','图数据与 RAG / 关系导航和语义检索协作','建议图语义优先、事务存储可靠、检索索引可重建。图数据库不是免索引的万能存储。',[
 ('A · 图事实与关系',['Person / Household / Project / Conversation','Message / Evidence / Memory / SkillVersion','边有方向、类型、时间、来源与可见范围','授权、技能版本和执行状态用精确查询']),
 ('B · 常规查询依靠索引',['聊天列表：(scope, project, updatedAt, id)','消息顺序：(chatID, sequence)','技能筛选：(package, version, platform)','有界邻接遍历 + 游标分页，不扫描全图']),
 ('C · RAG 检索路径',['Identity / scope → 允许的源集合','BM25 / 向量召回 → 有界图关系扩展','重验版本与权限 → 排序 / 去重 → 引用','embedding 按模型与维度版本化']),
 ('D · 文档与媒体分开存',['原文 / 图片 / 帧：BlobStore + 内容哈希','分块：sourceID / offset / timestamp','全文、向量是派生索引，可重建','权限 / 删除 / 更新事件驱动失效']),
 ('E · 推荐落地方式',['C GraphStore 服务封装图与查询契约','默认候选：SQLite C 事务 / 索引 / FTS','向量模块独立；UI 不接触物理表','底层仍是关系引擎，须明确确认取舍']),
 ('F · 完全不用关系引擎的备选',['C 事务 KV 存节点、边和复合索引','需自行维护唯一性、反向边与迁移','全文 / 向量 / blob 仍要独立组件','成本更高；先基准验证再定选型'])])

diagram('09b-skills-catalog','Skills 与商店 / 一份包，多层启用与版本锁定','全局配置属于当前身份；机器本地仓库只是下载缓存，不自动赋予其他身份使用权。',[
 ('来源与下载',['统一 Dunlin Catalog v1 · 提案','官方精选源 + 用户添加同协议 URL','kind：skill / plugin / theme；签名 / hash','来源、发布者、兼容声明分别展示']),
 ('本地版本仓库',['packageID + sourceID + version + digest','不可变包；并存多个已下载版本','下载 ≠ 启用；卸载前检查引用','检查更新入口在所有列表一致']),
 ('全局 → 项目 → 对话',['每层：继承 / 启用版本 / 关闭','项目可禁用全局项、选本地或商店','对话可临时调整；硬性策略禁用不可越过','显示最终生效来源与本次修改范围']),
 ('回合快照与版本切换',['每轮冻结 effective set + digest','列表更新只改选定 scope 的引用','运行中保持旧快照；下轮生效','旧版可回退；撤回包隔离并提示']),
 ('Skills 与权限分离',['Skill 是流程与说明，不是授权票据','含脚本仍通过 Tool / Grant Broker','身份 / 平台 / 工具依赖准入检查','自动形成的技能先草稿与来源核查']),
 ('真实上游兼容边界',['DSH 存在插件市场实现，默认无源','不能声称已有统一权威跨生态商店','异构上游由精选发布流程生成索引','客户端只接同一目录协议'])])

diagram('09c-agent-collaboration','多 Agent / 父子任务树与项目多会话协作','以下持久消息、租约和唤醒规则是 Dunlin 提案；参考 DSH 子 Agent / Team，非直接等价兼容。',[
 ('AgentSupervisor · 父子任务',['spawn / followup / send / wait / cancel','独立上下文 / parent / depth / runID','总并发、深度、预算与期限上限','子权限 ≤ 父可委派权限；结果保留出处']),
 ('ProjectCoordination · 平级聊天',['显式加入同一 project / team scope','Inbox / outbox / ack / cursor / replyTo','接收消息 ≠ 自动启动新回合','发送者身份与共享内容范围校验']),
 ('任务板与文件所有权',['声明任务与文件租约 / 续约 / 到期','写前仍需路径身份、基线 hash 校验','Git worktree 可选；没有 Git 也可用','冲突形成待合并产物，不静默覆盖']),
 ('持久化与重启',['消息 ID 去重 / 事务 outbox / checkpoint','重启恢复任务状态与投递游标','不能承诺外部副作用 exactly-once','unknown 不因重试 / 换 agent 被抹掉']),
 ('取消、失败与权限变化',['父取消向后代传播，等待效果排空','撤销授权影响后续准入并取消可取消任务','子失败不把整个项目标记为成功','跨身份分享需明确授权，不复制私有历史']),
 ('参考与本地现状',['参考 Codex 的委派 / 消息 / 等待 / 中断','DSH rc.3：subagent；Team 在 experimental','Dunlin C 这些服务当前仍需实现','不移植 TypeScript Agent Loop 到核心'])])

diagram('09d-permission-lifecycle','权限与授权租约 / 撤销要有可核对的结果','GrantBroker 是 C 底层工具插件；界面显示本应用对话产生的授权，不声称管理整台机器所有权限。',[
 ('1 · 授权请求与范围',['principal / chat / plugin / tool / target','操作、参数摘要、平台、期限与用途','单次 / 本回合 / 限时租约可选','敏感 OS 认证交给系统，不保存密码']),
 ('2 · 准入与续期',['开始时间、到期、剩余时长可见','单调时钟计时 + 持久墙钟审计','重启不扩大租约；身份切换即重验','过期或策略变更拒绝新操作']),
 ('3 · 一键撤销状态机',['立即封禁新准入 → 取消可取消动作','调用相应 adapter / helper 进行清理','必要时弹系统认证 / 跳系统设置','应用租约已撤销 ≠ OS 权限已撤销']),
 ('4 · 协议适配清单',['进程提权：sudo / polkit / UAC / helper','OAuth 撤销端点 / API token / 会话凭证','MCP / 插件能力经统一准入检查','各协议 revocable / nativeStep 能力声明']),
 ('5 · 统一管理的权限',['文件读写 / 命令 / 网络 / 凭据','麦克风 / 摄像头 / 屏幕 / 自动化','记忆 / 家庭分享 / 云账号 / 插件','设备或长期系统权限另列系统状态']),
 ('6 · 状态与边界',['已撤销 / 系统待操作 / 失败 / 效果未知','sudo 缓存清理不等于改系统免密规则','已执行命令、上传和外部授权另有影响','保留最小撤销回执，不泄露认证秘密'])])

diagram('09e-extension-protocol','多语言扩展与主题 / C Broker 是唯一权威','Node/Python 是独立扩展宿主；复杂语言与 React 不进入 C 内核。三平台采用同一语义契约。',[
 ('C Plugin / Capability Broker',['版本握手 / 身份 / 作用域 / 能力清单','标准会话、授权、效果状态由 C 持有','可信宿主权限 / 已验证沙箱两种级别','独立进程本身不能阻止绕过 Broker']),
 ('Node + 固定 DSH 兼容层',['Cordis 生命周期 / remote / slot 适配','后端工具、配置和服务逐包核对','不能把 JSON-RPC 通道等同 DSH 兼容','未经适配的 Node 原生模块明确拒绝']),
 ('Python 独立 worker · 推荐',['小请求：受管 stdio JSON-RPC','长驻：本地 socket / Windows pipe','独立虚拟环境、依赖锁、退出与限额','CPython 不嵌入核心；任意 wheel 非承诺']),
 ('大数据面',['控制面只传句柄、元数据、hash','授权临时文件 / Arrow IPC / mmap','大小 / schema / 所有者 / 生命周期校验','背压、超时、引用释放与崩溃回收']),
 ('统一皮肤入口',['内置科技白 / 科技黑永远可恢复','适配过的 DSH theme → 原生 tokens','任意 CSS 只作用于兼容 Web surface','同名主题显示原生 / 网页覆盖范围']),
 ('UI 接入等级',['声明式原生贡献 / React 完整容器','跨 slot 插件保持同一 React 上下文','全局 root / Electron 接管需移植','预览失败回退；权限与身份提示不换皮'])])

diagram('07-media-ports','语音、视频与回看 / 媒体流和聊天记录分层','AI 服务能力不同；转录不是所有服务都会返回，关键帧也不等于完整录像。',[
 ('独立通话入口',['语音：麦克风 / 扬声器 / 挂断','视频：另加摄像头预览 / 切换镜头','升降级重验权限与服务能力','AI 无视频输出时显示头像与状态']),
 ('平台媒体与服务协议',['AVFoundation 或对应系统适配','WebRTC / 服务商 WebSocket','音频、视频、转录、工具分别协商','原始流有界缓冲，不塞入事件日志']),
 ('对话文本记录',['服务商最终文本原样保存并标来源','partial 只暂显；按 turn/item ID 去重','缺少文本：可启用 ASR 并标自动转录','识别缺口可见；不伪造说话内容']),
 ('关键帧与回看',['用户可开关关键帧记录及保留期','抽样 / 场景变化 → 帧 + 时间戳','时间轴对应文本、帧和工具结果','仅帧时明确“关键帧回看”，非视频播放']),
 ('身份与权限',['track / speaker / principal 分离','识别只做候选，未知不写个人记忆','访客加入 / 身份变化暂停私有上下文','媒体保存与云端上传分别说明范围']),
 ('结束、删除与记忆',['挂断停止设备与传输，保留已提交记录','转录可作为候选证据，帧 OCR 另标来源','共享图 / RAG 沿用来源权限与删除链','原始录音录像单独选择，默认不开启'])])

# Global settings/list helpers.
def listhead(s,label,help_,button=None,href=None):
 s.text(355,282,label,20,weight=600);s.text(355,312,help_,13,s.mute)
 if button:s.btn(1151,260,192,button,False,href)
def row(s,y,name,detail,tag='',enabled=True,update=False,scope='project'):
 versionpage={'global':'57b-global-versions','project':'57-skill-versions','chat':'57c-chat-versions','plugin':'57d-plugin-versions'}[scope]
 s.rect(355,y,988,108,s.bg,10,s.line);s.text(377,y+31,name,17,weight=600);s.text(377,y+59,detail,13,s.mute)
 if tag:s.pill(377,y+72,192,tag)
 if update:s.btn(1094,y+22,112,'更新',False,versionpage)
 s.link(versionpage,lambda:s.text(1049,y+48,'版本 ▾',13,s.mute,anchor='end'));s.toggle(1276,y+29,enabled)
 if scope=='project':s.link('52-project-skills',lambda:s.text(741,y+88,'恢复继承',12,'#3275C3'))

s=SVG('50-identities','41 / 身份切换 · 个人与家庭','所有桌面平台可切换身份；演示人物和家庭为虚构。共享身份不汇总个人私密聊天。');s.settings('identity','身份与家庭','选择接下来使用的空间，每个身份有独立聊天、偏好与授权。')
for x,name,sub,color in [(355,'陈舟','个人空间 · 当前','#DCEAFE'),(692,'林岚','个人空间','#E8E3FA'),(1029,'我们的家','家庭共享空间','#E0EEE8')]:
 s.rect(x,271,314,260,s.bg,13,s.line);s.circle(x+157,335,32,color);s.text(x+157,343,name[0],23,'#47658D',600,anchor='middle');s.text(x+157,406,name,23,weight=600,anchor='middle');s.text(x+157,440,sub,13,s.mute,anchor='middle');s.btn(x+72,466,170,'正在使用' if x==355 else '切换到此空间',x==355,'65-identity-transition')
s.btn(355,558,190,'＋ 添加身份');s.card(355,637,988,179,'设备端的自动路由',['已登记的人脸或声纹可以识别候选成员；识别不确定时使用访客或家庭共享模式。','检测到同空间多人时提示切换共享空间，只使用允许家庭共享的内容。','可在设备上确认成员、取消识别或回到手动选择。']);s.save()

s=SVG('51-global-skills','42 / 全局 Skills · 已下载列表','全局属于当前身份。右侧快速开关；下载、启用与版本更新分开；点击版本可选已下载旧版。');s.settings('skills','Skills','为陈舟管理通用工作方法。项目和聊天可以单独调整。')
listhead(s,'已下载  4','这些 Skills 已保存在本地；开启后用于新回合。','浏览 Skills 商店','55-marketplace')
for i,args in enumerate([('代码检查','精选来源 · v1.4.0 · 支持当前平台','全局启用',True,True),('文档整理','精选来源 · v2.1.0','全局启用',True,False),('数据分析','团队来源 · v1.2.0','全局关闭',False,True),('家庭日程','本地草稿 · v0.1.0','待审核',False,False)]):row(s,343+i*123,*args,scope='global')
s.text(355,879,'已下载的版本可以并存；更新前选择影响范围。',13,s.mute);s.save()

s=SVG('52-project-skills','43 / 项目属性 · Skills 继承与覆盖','点击侧栏项目图标进入属性；关闭全局项、安装项目专用项或从本地仓库选取。');s.shell(selected='projects',title='Dunlin C / 项目属性',project=True)
s.text(335,218,'项目属性',27,weight=600);s.link('17-project-settings',lambda:s.text(335,262,'基本信息',14,s.mute));s.text(448,262,'Skills',14,'#007AFF',600);s.text(540,262,'协作与权限',14,s.mute);s.line_(335,282,1350,282)
s.text(355,326,'在这个项目中使用',19,weight=600);s.btn(974,301,170,'从本地仓库选择',False,'53-local-skills');s.btn(1158,301,185,'浏览商店',False,'55-marketplace')
for i,(name,origin,on) in enumerate([('代码检查','继承全局 · v1.4.0',True),('文档整理','本项目关闭 · 全局仍启用',False),('发布检查','项目专用 · v1.0.0',True)]):row(s,365+i*128,name,origin,'仅影响本项目',on,i==0)
s.rect(355,773,988,90,s.panel,10);s.text(377,807,'更改从下一回合生效',17,weight=600);s.text(377,838,'对话内可继续调整；组织强制禁用的技能不会被下层重新开启。',13,s.mute);s.save()

s=SVG('53-local-skills','44 / 从本地仓库选择 Skills','当前项目可选择已下载包，无需再次下载；列表仅展示当前身份有权使用的内容。');s.shell(title='Dunlin C / 项目属性',project=True)
x,y=s.modal('从本地仓库添加','添加到 Dunlin C 项目 · 不改变全局设置',820,644)
s.rect(x+30,y+108,760,44,s.panel,8);s.text(x+47,y+136,'搜索名称、标签或来源',14,s.mute)
for i,(name,detail,chosen) in enumerate([('数据分析','v1.2.0 · 已下载 · Python 工具依赖待配置',True),('文档整理','v2.1.0 · 当前项目关闭',False),('发布检查','v1.0.0 · 已在本项目启用',False),('代码检查','v1.4.0 · 继承全局',False)]):
 yy=y+184+i*86;s.rect(x+31,yy,22,22,'#007AFF' if chosen else s.bg,5,s.line)
 if chosen:s.icon(x+32,yy,'check','#FFFFFF')
 s.text(x+69,yy+18,name,17,weight=500);s.text(x+69,yy+45,detail,13,s.mute);s.line_(x+30,yy+67,x+790,yy+67)
s.text(x+30,y+558,'已选 1 项 · 添加前会检查依赖与使用权限。',13,s.mute);s.btn(x+548,y+581,100,'取消',False,'52-project-skills');s.btn(x+662,y+581,128,'添加到项目',True,'52-project-skills');s.save()

s=SVG('54-chat-skills','45 / 对话 Skills · 本轮生效清单','输入框 Skills 按钮打开；可调整继承配置、添加本地版本；运行中修改用于下一回合。');s.shell(title='Dunlin C / 完善配置页面',project=True);s.composer(x=337,w=688,project=True)
x,y=s.modal('这段聊天的 Skills','继承 Dunlin C 项目 · 2 项启用',790,596)
for i,(name,detail,on) in enumerate([('代码检查','继承全局 → 项目 · v1.4.0',True),('发布检查','继承项目 · v1.0.0',True),('文档整理','项目默认关闭 · 本聊天可单独调整',False)]):
 yy=y+115+i*112;s.rect(x+30,yy,730,94,s.panel,10);s.text(x+51,yy+33,name,17,weight=500);s.text(x+51,yy+65,detail,13,s.mute);s.toggle(x+697,yy+30,on);s.link('57c-chat-versions',lambda yy=yy:s.text(x+584,yy+34,'版本 ▾',12,s.mute));s.link('54-chat-skills',lambda yy=yy:s.text(x+584,yy+69,'恢复继承',12,'#3275C3'))
s.btn(x+30,y+468,214,'＋ 从本地仓库添加',False,'53b-local-chat-skills');s.text(x+30,y+553,'本聊天的覆盖设置可随时恢复继承。',13,s.mute);s.btn(x+574,y+514,186,'完成 · 下回合生效',True,'18-project-chat');s.save()

s=SVG('55-marketplace','46 / 商店 · Skills 与插件统一来源','目录中的名称和下载量不构成官方背书；精选源为计划建立，示例包仅用于设计。');s.settings('store','商店','发现 Skills、工具插件和皮肤，安装前查看来源与权限。')
s.text(355,273,'Skills',17,'#007AFF',600);s.link('56-plugin-market',lambda:s.text(446,273,'插件',17,s.mute));s.text(531,273,'皮肤',17,s.mute);s.btn(1180,251,163,'管理来源',False,'63-catalog-sources')
s.rect(355,301,988,43,s.panel,8);s.text(375,329,'搜索已启用商店中的 Skills',14,s.mute)
for i,(name,sub,tag) in enumerate([('代码检查','阅读变更，检查关键行为与回归','精选来源'),('文档整理','把零散资料组织成可引用内容','精选来源'),('数据分析','清洗表格，生成可复查的分析步骤','团队来源'),('发布检查','整理发布项与待处理问题','精选来源')]):
 x=355+(i%2)*505;yy=372+(i//2)*221;s.card(x,yy,483,196,name,[sub]);s.pill(x+22,yy+96,124,tag);s.text(x+22,yy+159,'示例包 · 兼容性待验证',12,s.mute);s.btn(x+323,yy+134,136,'查看并安装',False,'66-package-detail')
s.text(355,867,'安装范围在详情中确认；从项目进入时预选该项目。',14,s.mute);s.save()

s=SVG('56-plugin-market','47 / 插件商城 · 能力与兼容级别','统一目录协议供多个来源使用；安装与激活分开，TypeScript / Python / 原生插件分别声明宿主要求。');s.settings('store','插件商城','扩展工具、界面与皮肤。查看适用平台和缺少的能力后再启用。')
s.link('55-marketplace',lambda:s.text(355,273,'Skills',17,s.mute));s.text(445,273,'插件',17,'#007AFF',600);s.link('45-themes',lambda:s.text(530,273,'皮肤',17,s.mute));s.btn(1180,251,163,'管理来源',False,'63-catalog-sources')
for i,(name,detail,tag) in enumerate([('思考摘要翻译','DSH · TypeScript · 需要会话兼容界面','需适配'),('数据工作台','Python worker · 只处理获准的数据集','依赖待配置'),('暮色','DSH 主题 · 原生颜色 + 网页扩展区域','主题适配示例')]):
 yy=326+i*162;s.card(355,yy,988,140,name,[detail]);s.pill(377,yy+93,167,tag);s.btn(1170,yy+55,147,'查看详情',False,'66-package-detail')
s.text(355,870,'安装成功不代表上游插件的全部功能已经兼容。',13,s.mute);s.save()

s=SVG('57-skill-versions','48 / Skills 更新与版本回退','所有列表共用此页；不可变版本并存，变更选定作用范围，当前运行继续使用已冻结版本。');s.shell(title='Dunlin C / Skills')
x,y=s.modal('代码检查 · 版本','当前范围：Dunlin C 项目',810,644)
for i,(v,d,tag) in enumerate([('v1.5.0','可更新 · 签名与兼容声明待检查','下载并切换'),('v1.4.0','已下载 · 当前项目使用','当前版本'),('v1.3.2','已下载 · 其他 2 个项目使用','使用此版本')]):
 yy=y+116+i*108;s.rect(x+30,yy,750,89,s.panel,10);s.text(x+51,yy+32,v,17,weight=600);s.text(x+51,yy+63,d,13,s.mute);s.btn(x+610,yy+25,147,tag,i==0)
s.rect(x+30,y+463,750,90,'#EDF4FF',10);s.text(x+49,y+495,'只更新本项目',17,'#326AA8',600);s.text(x+49,y+526,'其他项目和全局仍保持原版本；当前回合完成后生效。',14,'#536D8B');s.btn(x+620,y+578,160,'完成',True,'52-project-skills');s.save()

s=SVG('58-permissions','49 / 授权中心 · 时长与一键撤销','固定授权按钮可进入；本页聚合本应用对话产生的授权，系统权限有单独状态与撤销边界。');s.settings('permissions','授权记录','陈舟 · 只显示你在 Dunlin C 对话中确认的授权。')
s.text(355,278,'生效中  3',20,weight=600);s.text(529,278,'历史记录',15,s.mute);s.btn(1164,256,179,'撤销全部应用授权',False,'59d-revoke-batch')
for i,(name,detail,time_) in enumerate([('项目命令执行','完善配置页面 · 限当前项目 · 本地执行','已授权 8 分钟 / 共 15 分钟'),('系统管理操作','部署服务 · 一次受管提权 · 操作进行中','已授权 1 分钟 / 单次'),('家庭日历账号','安排周末活动 · 云账号授权','已授权 2 天 / 需远端撤销')]):
 yy=320+i*165;s.card(355,yy,988,141,name,[detail]);s.text(377,yy+104,time_,13,'#3275C3');s.btn(1169,yy+51,148,'撤销',False,['59c-revoke-local','59-revoke-result','59b-revoke-cloud'][i])
s.rect(355,835,988,57,s.panel,9);s.text(377,870,'系统麦克风 / 摄像头 / 自动化权限：查看系统设置  ↗',14,s.mute);s.save()

s=SVG('59-revoke-result','50 / 撤销授权 · 应用与系统结果分开','底层停止新准入并执行撤销适配器；系统要求认证或手动操作时明确呈现，不伪报撤销成功。');s.shell(title='授权记录')
x,y=s.modal('应用授权已撤销','「部署服务」中的系统管理操作',792,622)
s.pill(x+30,y+111,170,'应用租约已撤销');s.lines(x+30,y+173,['Dunlin C 已阻止此授权启动新操作。','正在执行的操作已请求停止，最终结果仍在确认。'],16,step=31)
s.rect(x+30,y+262,732,147,s.panel,11);s.text(x+51,y+296,'系统操作需要继续确认',18,weight=600);s.lines(x+51,y+332,['清理对应系统凭据可能需要系统认证。','请在操作系统弹出的窗口完成；应用不会读取或保存密码。'],14,s.mute,28)
s.text(x+30,y+454,'授权时长：1 分 12 秒 · 撤销时间：14:32',14,s.mute);s.text(x+30,y+487,'已执行的修改不会随撤销恢复。',13,s.mute);s.btn(x+353,y+550,160,'稍后处理',False,'58-permissions');s.btn(x+527,y+550,235,'继续完成系统撤销',True,'58-permissions');s.save()

def call(slug,video=False):
 s=SVG(slug,'52 / 视频通话' if video else '51 / 语音通话','独立通话窗口；示例 AI 不输出视频。挂断结束采集与连接，文本和已启用的关键帧可在聊天中回看。',dark=True)
 s.rect(310,108,820,815,'#15191F',18,'#313946')
 for i,c in enumerate(['#ED6A5E','#F4BF50','#61C454']):s.circle(336+i*20,132,6,c)
 s.text(720,180,'Dunlin C · '+('视频通话' if video else '语音通话'),18,'#EEF2F8',600,anchor='middle')
 if video:
  s.rect(340,212,760,383,'#27313A',12);s.rect(858,235,214,130,'#4B5A64',9);s.text(965,303,'我的摄像头预览',15,'#E6EDF4',anchor='middle');s.text(965,338,'示例画面',12,'#B8C7D3',anchor='middle');s.circle(624,363,52,'#385371');s.text(624,379,'D',42,'#EDF4FF',600,anchor='middle');s.text(624,464,'AI 正在查看你分享的画面',19,'#EDF4FF',anchor='middle');s.text(624,502,'对方未提供视频画面',13,'#B8C7D3',anchor='middle')
 else:
  s.circle(720,341,77,'#294567');s.text(720,365,'D',61,'#E7F0FE',600,anchor='middle');s.text(720,466,'我在听',27,'#EEF3FC',600,anchor='middle');s.text(720,511,'▂  ▄  ▆  ▃  ▅  ▇  ▃  ▄  ▂',24,'#74AEFF',anchor='middle')
 s.text(720,633,'03:24  ·  本地 AI 服务  ·  陈舟',14,'#B4BFCC',anchor='middle')
 s.text(720,675,'文本记录开启'+(' · 关键帧记录开启' if video else ' · 原始录音未保存'),13,'#B4BFCC',anchor='middle')
 for i,(name,ic) in enumerate([('静音','mic'),('关闭摄像头' if video else '扬声器','video' if video else 'speaker'),('挂断','phone')]):
  xx=531+i*189;s.circle(xx,770,33,'#CF4C54' if i==2 else '#303A47');s.icon(xx-10,760,ic,'#FFFFFF');s.text(xx,829,name,14,'#DFE8F4',anchor='middle')
 s.link('64-call-replay',lambda:s.text(720,883,'查看文字记录  →',13,'#85B6FF',anchor='middle'));s.save()
call('60-audio-call');call('61-video-call',True)

s=SVG('62-collaboration','53 / 项目协作 · 会话与子 Agent','UI 只是 C 协作服务的视图；平级聊天主动加入协作，子 Agent 在父任务下独立运行。');s.shell(title='Dunlin C / 项目协作',project=True)
s.text(335,218,'项目协作',27,weight=600);s.btn(1163,193,181,'邀请项目内聊天');s.text(335,261,'2 段聊天协作中 · 共享任务与明确发送的消息',14,s.mute)
for x,t,ls in [(335,'完善配置页面',['主会话 · 陈舟','任务：设置页面与交互','文件：SettingsView.swift']), (861,'检查模型配置',['协作会话 · 陈舟','任务：配置格式和错误提示','文件：ModelProfile.c'])]:s.card(x,299,490,179,t,ls)
s.text(335,526,'子 Agent',19,weight=600)
for i,(name,stat,task) in enumerate([('reviewer','运行中','审查设置页改动，不修改文件'),('researcher','已完成','整理模型字段与来源')]):
 yy=550+i*86;s.rect(335,yy,1016,69,s.panel,9);s.text(356,yy+28,name,16,weight=500);s.text(356,yy+53,task,13,s.mute);s.pill(1051,yy+20,113,stat);s.btn(1186,yy+15,142,'查看消息')
s.card(335,755,1016,128,'来自协作会话',['检查模型配置：字段说明已经确认，请继续页面调整。','这里只共享主动发送的内容；文件写入仍会检查最新内容，冲突时提示合并。']);s.save()

s=SVG('63-catalog-sources','54 / 商店来源 · 一个目录协议','Dunlin Catalog v1 是提案；官方精选源待建设，上游不符协议由发布流程适配，客户端不加载未知协议。');s.settings('store','商店来源','管理 Skills、插件和皮肤的目录地址与信任信息。')
for i,(name,info,state) in enumerate([('Dunlin 官方精选','官方目录计划 · 建设完成后提供真实地址','待建设'),('团队来源','https://catalog.example.org/dunlin/v1/index.json','示例源')]):
 yy=272+i*141;s.card(355,yy,988,119,name,[info]);s.pill(1164,yy+20,153,state)
s.field(355,597,988,'添加第三方目录链接','https://…/index.json');s.text(355,691,'检查协议版本、签名、包摘要、发布者及支持平台后再添加。',14,s.mute);s.btn(1129,721,214,'验证并添加来源');s.text(355,847,'无法识别的目录会显示原因；不会静默切换下载地址。',13,s.mute);s.save()

s=SVG('64-call-replay','55 / 通话记录 · 文本与关键帧回看','最终文本优先；外部 ASR 标明自动转录。关键帧记录不等于完整录音录像，缺失片段明确标注。');s.shell(title='Dunlin C / 通话记录')
s.text(335,218,'视频通话 · 7 分 12 秒',25,weight=600);s.text(335,253,'今天 14:20 · 陈舟 · 文本 + 关键帧',14,s.mute);s.btn(1181,191,170,'保存与保留设置',False,'46-media-settings')
s.rect(335,293,1016,95,s.panel,10);s.icon(357,325,'video');s.text(392,328,'关键帧回看',18,weight=600);s.text(392,358,'未录制完整视频和音频；以下帧与文字按时间对齐。',14,s.mute)
for i,(time_,text_,src) in enumerate([('00:12','帮我看看桌面这几个按钮怎么排更清楚。','我 · 自动转录'),('00:18','可以把附件、工作能力和通话入口分成三个区。','Dunlin C · 服务商文本'),('02:36','这一段没有可用文字记录。','转录缺口')]):
 yy=433+i*137;s.text(335,yy,time_,13,s.mute);s.text(422,yy,src,13,s.mute);s.text(422,yy+35,text_,16);s.line_(335,yy+91,1065,yy+91)
for yy,tt in [(415,'00:12'),(689,'02:36')]:
 s.rect(1100,yy,251,132,'#DCE5EF',10);s.text(1225,yy+63,'关键帧示例',16,'#69819A',anchor='middle');s.text(1225,yy+103,tt,12,'#69819A',anchor='middle')
s.text(335,879,'保留 30 天 · 删除记录将同步清理独占帧、转录索引和派生记忆来源。',13,s.mute);s.save()

s=SVG('65-identity-transition','56 / 切换身份 · 保护正在进行的活动','身份切换不等同模型切换；旧身份私有历史、授权与媒体不能带入新空间。');s.shell(title='为周末安排活动')
x,y=s.modal('切换到我们的家','接下来使用家庭共享的聊天、资料与记忆。',790,574)
s.card(x+30,y+112,730,170,'当前个人空间还有活动',['1 个命令正在运行 · 将请求停止并等待状态确认','麦克风将停止采集，通话记录保留在原个人聊天','草稿与历史保留在陈舟的个人空间'])
s.text(x+30,y+329,'家庭成员只能看到你明确共享的内容。',17,weight=500);s.text(x+30,y+365,'身份无法确认时不会继续加载个人记忆。',14,s.mute);s.btn(x+371,y+490,133,'留在当前空间',False,'12-chat');s.btn(x+518,y+490,242,'停止活动并切换',True,'50-identities');s.save()

s=SVG('66-package-detail','57 / 安装详情 · 来源、版本与范围','商店包详情适用于 Skill、插件和皮肤；签名有效不等于代码安全或功能完全兼容。');s.settings('store','代码检查','Skill · 精选来源示例 · v1.5.0')
s.card(355,270,988,134,'帮助检查项目改动',['整理变更范围、检查重要行为，并指出仍需验证的内容。','发布者：示例工作组 · 包类型：Skill · 更新说明：改善审阅步骤'])
s.field(355,453,475,'安装到','Dunlin C 项目  ▾');s.field(864,453,479,'版本','v1.5.0  ▾')
s.card(355,556,988,171,'使用要求',['适用平台：macOS / Linux / Windows · 需要项目文件读取工具','Skill 的启用不会自动授权读写文件、执行命令或访问云账号。','来源签名、包摘要和兼容结果在实际安装前校验。'])
s.btn(1120,790,223,'下载并在本项目启用',True,'52-project-skills');s.text(355,859,'来源与描述是示例数据，尚无真实商店或安装行为。',13,s.mute);s.save()

s=SVG('67-knowledge-base','58 / 知识库 · 来源与检索状态','原文保留出处；向量与全文索引可重建。不是把所有聊天、权限和私人数据都自动做成 RAG。');s.settings('memory','知识库','为当前身份添加可检索资料，保持来源范围与版本清晰。')
s.btn(1153,257,190,'＋ 添加资料');s.text(355,281,'陈舟的资料',20,weight=600)
for i,(name,detail,state) in enumerate([('产品设计文档','项目可见 · 12 个文件 · 原文留在本机','可检索'),('家庭设备说明书','家庭共享 · 3 个文件','可检索'),('通话整理','个人私有 · 自动转录需复核','等待确认')]):
 yy=326+i*154;s.card(355,yy,988,131,name,[detail]);s.pill(1160,yy+20,155,state);s.text(377,yy+105,'查看来源  ·  更改范围  ·  更新索引  ·  删除',13,'#3275C3')
s.text(355,850,'授权记录与 API 密钥不进入知识库；搜索只覆盖当前身份允许的来源。',13,s.mute);s.save()

# Revised main entry points.
s=SVG('17-project-settings','08 / 项目属性 · 基本信息','点击项目图标进入属性；项目 Skills、协作和权限各有入口；目录变更不重绑已有活动回合。');s.shell(selected='projects',title='Dunlin C / 项目属性',project=True)
s.text(335,218,'项目属性',27,weight=600);s.text(335,262,'基本信息',14,'#007AFF',600);s.link('52-project-skills',lambda:s.text(448,262,'Skills',14,s.mute));s.link('62-collaboration',lambda:s.text(540,262,'协作与权限',14,s.mute));s.line_(335,282,1350,282)
s.field(355,325,988,'项目名称','Dunlin C');s.field(355,418,988,'本地文件夹','~/workspace/dunlin-c');s.field(355,511,475,'默认模型','跟随全局默认  ▾');s.field(864,511,479,'工具策略','编辑和命令 · 按操作授权  ▾')
s.text(355,620,'项目指令',14,s.mute);s.rect(355,640,988,104,s.panel,10);s.lines(376,675,['保持 C 核心与平台的职责边界。','修改文件前查看现状，完成后说明验证结果。'],16,step=31);s.btn(1181,793,162,'保存更改',True,'15-project-home');s.link('52-project-skills',lambda:s.text(355,882,'Skills：继承 2 项 · 项目专用 1 项  →',14,'#3275C3'));s.save()

s=SVG('45-themes','36 / 外观 · 内置与第三方皮肤','科技白 / 科技黑内置；DSH 主题须适配原生颜色或只作用网页区域。统一入口明确显示覆盖范围。');s.settings('theme','外观与皮肤','选择整体外观；第三方主题可以先预览，再决定应用。')
for i,(name,bg,fg,detail) in enumerate([('科技白','#FFFFFF','#283444','内置 · 全部界面'),('科技黑','#171C23','#E7EEF8','内置 · 全部界面'),('暮色','#29333E','#E4D4AF','第三方示例 · 已适配原生颜色')]):
 x=355+i*337;s.rect(x,274,314,292,s.bg,12,s.line);s.rect(x+19,293,276,156,bg,9,'#D7E0EA');s.rect(x+29,303,66,136,'#657185',5);s.line_(x+107,333,x+272,333,fg);s.line_(x+107,354,x+247,354,fg);s.rect(x+107,396,165,34,bg,5,fg);s.text(x+20,489,name,21,weight=600);s.text(x+20,524,detail,12,s.mute)
s.card(355,608,988,144,'网页区域专用皮肤',['某些 DSH TypeScript 皮肤只改变插件界面，原生侧栏和授权窗口继续使用所选内置外观。','需要替换整个窗口的皮肤会标注「需移植」，不会当作完整原生皮肤启用。'])
s.btn(355,796,192,'浏览皮肤商店',False,'56-plugin-market');s.btn(1140,796,203,'应用所选皮肤',True,'18-project-chat');s.save()

s=SVG('46-media-settings','37 / 语音与视频 · 设备与记录','语音视频分开协商；记录文本优先，关键帧可选，完整音视频默认不录制。');s.settings('media','语音与视频','选择设备、AI 服务与通话记录方式。')
for i,(label,value) in enumerate([('麦克风','系统默认  ▾'),('扬声器','系统默认  ▾'),('摄像头','系统默认  ▾'),('实时 AI 服务','选择已配置的服务  ▾')]):
 yy=279+i*77;s.text(355,yy,label,16,weight=500);s.btn(1044,yy-23,299,value);s.line_(355,yy+27,1343,yy+27)
for i,(label,detail,on) in enumerate([('保存通话文本','服务商最终文本；无文本时提示是否启用自动转录',True),('保存视频关键帧','按时间回看，可能包含敏感画面 · 保留 30 天',False),('保存完整录音录像','独立选择；开启前说明存储范围和保留期',False)]):
 yy=617+i*88;s.text(355,yy,label,16,weight=500);s.text(355,yy+28,detail,13,s.mute);s.toggle(1276,yy-15,on)
s.save()

s=SVG('47-media-call','38 / 通话入口 · 语音与视频分别开始','输入栏右上方独立语音和视频按钮；缺少能力或设备权限时先提示，不静默开启摄像头。');s.shell(title='为周末安排活动');s.composer()
x,y=s.modal('开始 AI 通话','继续这段聊天，使用已配置的实时服务。',790,514)
s.card(x+30,y+113,352,204,'语音通话',['麦克风与扬声器','保存最终文字记录']);s.btn(x+53,y+250,306,'开始语音通话',True,'60-audio-call')
s.card(x+408,y+113,352,204,'视频通话',['语音 + 摄像头分享','关键帧记录可单独开启']);s.btn(x+431,y+250,306,'开始视频通话',False,'61-video-call')
s.text(x+30,y+375,'AI 能看画面，不代表会返回视频。',15,s.mute);s.text(x+30,y+406,'服务缺少转录时，可选择自动转录或保留文字缺口。',14,s.mute);s.btn(x+600,y+445,160,'设备与记录设置',False,'46-media-settings');s.save()

s=SVG('27-extensions','18 / 插件管理 · 已安装与可用状态','插件、本地 Skills、皮肤共享包仓库与来源管理，但激活机制和权限各自明确。');s.settings('extensions','插件','管理当前身份已安装的工具和界面扩展。');listhead(s,'已安装  3','示例状态；实际兼容性尚待开发验证。','浏览插件商城','56-plugin-market')
for i,(name,detail,tag,on) in enumerate([('任务清单','TypeScript · 工具适配 · v1.0.0','待集成验证',False),('思考摘要翻译','DSH · React 会话界面 · 固定 rc.3','需要会话兼容界面',False),('数据工作台','Python · 隔离进程 · v0.1.0','依赖待配置',False)]):row(s,351+i*137,name,detail,tag,on,False,scope='plugin')
s.btn(355,805,194,'查看兼容说明',False,'43-plugin-compat');s.text(355,878,'停用先停止新调用；运行中的操作保留最终结果或未知状态。',13,s.mute);s.save()

# Extend memory entry with knowledge management without burying the new page.
s=SVG('49-memory-controls','40 / 记忆与知识库 · 分开管理','印象来自有证据的记忆，知识库来自明确纳入的资料；两者都按当前身份和来源范围隔离。');s.settings('memory','记忆与知识库','陈舟 · 可查看、纠正或忘记使用过的个人信息。')
s.card(355,272,988,163,'个性化记忆',['从已提交的聊天与明确反馈中提取候选，保留来源与有效期。','当前指令优先；从他人转述得出的印象不会作为本人确认事实。']);s.toggle(1276,300,True)
s.card(355,463,988,155,'知识库',['项目文档、说明书和明确加入的资料可以被检索并引用。','私人、家庭和项目资料分别设置可见范围。']);s.btn(1143,548,175,'管理知识库',False,'67-knowledge-base')
s.card(355,646,988,142,'纠正与忘记',['查看来源 / 修改偏好 / 删除候选记忆 / 停止从某段聊天学习','删除来源会让关联索引、摘要与派生印象失效。']);s.text(355,864,'查看我的记忆  →       查看家庭共享记忆  →',14,'#3275C3');s.save()

# Align main workbenches with new grouped composer and dedicated entry points.
workbench('18-project-chat','09 / 项目工作台 · 科技白')
workbench('30-dark-chat','21 / 项目工作台 · 科技黑',True)

# Scope-specific prototype states; links retain the caller's scope.
def clone_scope(original,newid,newtitle,replacements):
 raw=(S/(original+'.svg')).read_text()
 prev=next(p for p in PAGES if p['id']==original)
 raw=raw.replace(prev['title'],newtitle).replace(original+'.svg',newid+'.svg')
 raw=raw.replace('>'+original+'<','>'+newid+'<')
 for a,b in replacements:raw=raw.replace(a,b)
 (S/(newid+'.svg')).write_text(raw)
 PAGES.append(dict(id=newid,title=newtitle,description='作用范围明确保留；示例数据，全部功能尚未实现。',group='界面'))
clone_scope('53-local-skills','53b-local-chat-skills','44b / 对话添加本地 Skills',[
 ('添加到 Dunlin C 项目 · 不改变全局设置','添加到「完善配置页面」 · 不改变项目设置'),
 ('当前项目关闭','项目关闭 · 可为本聊天启用'),('已在本项目启用','已在本聊天启用'),
 ('当前项目可选择','当前聊天可选择'),('添加到项目','添加到聊天'),('52-project-skills.svg','54-chat-skills.svg')])
clone_scope('57-skill-versions','57b-global-versions','48b / 全局更新 · 继承影响预览',[
 ('当前范围：Dunlin C 项目','当前范围：陈舟 · 全局配置'),('当前项目使用','全局当前使用'),
 ('只更新本项目','更新全局，影响继承者'),
 ('其他项目和全局仍保持原版本；当前回合完成后生效。','将影响 3 个继承项目；显式锁定版本的项目保持不变。'),
 ('52-project-skills.svg','51-global-skills.svg')])
clone_scope('57-skill-versions','57c-chat-versions','48c / 对话版本 · 仅此聊天覆盖',[
 ('当前范围：Dunlin C 项目','当前范围：完善配置页面 · 这段聊天'),
 ('当前项目使用','本聊天当前使用'),('只更新本项目','只更新这段聊天'),
 ('其他项目和全局仍保持原版本；当前回合完成后生效。','项目和全局仍保持原版本；本聊天当前回合完成后生效。'),
 ('52-project-skills.svg','54-chat-skills.svg')])
clone_scope('57-skill-versions','57d-plugin-versions','48d / 插件版本 · 兼容检查后切换',[
 ('代码检查 · 版本','任务清单 · 版本'),('当前范围：Dunlin C 项目','当前范围：陈舟的插件'),
 ('当前项目使用','当前激活版本'),('其他 2 个项目使用','曾使用的版本'),
 ('只更新本项目','停止旧调用，验证后激活'),
 ('其他项目和全局仍保持原版本；当前回合完成后生效。','旧调用先排空；新版本缺少兼容能力时保持原版。'),
 ('52-project-skills.svg','27-extensions.svg')])

s=board('09f-data-graph','关系图示例 / 成员关系不等于共享私人记忆','示例人物与资料为虚构。每条关系、来源和派生结果都携带范围；检索逐跳检查权限。')
for x,t,ls in [(76,'Person · 陈舟',['principal A']), (538,'Household · 我们的家',['household H']), (1000,'Person · 林岚',['principal B'])]:s.card(x,156,336,106,t,ls)
s.route([(412,209),(536,209)]);s.text(474,190,'memberOf',12,s.mute,anchor='middle')
s.route([(1000,209),(876,209)]);s.text(938,190,'memberOf',12,s.mute,anchor='middle')
for x,scope,source,evidence,memory in [
 (76,'仅 A 可见','个人聊天 A','陈舟的本人说明','个人偏好 · 更喜欢简洁回复'),
 (538,'家庭共享','共享聊天 H','家庭会话中确认的约定','家庭约定 · 周末一起整理相册'),
 (1000,'仅 B 可见','个人聊天 B','林岚的本人说明','个人偏好 · 喜欢详细步骤')]:
 s.route([(x+168,262),(x+168,330)]);s.text(x+180,303,'owns',12,s.mute)
 s.card(x,332,336,116,source,[scope+' · 消息有顺序与时间'])
 s.route([(x+168,448),(x+168,514)]);s.text(x+180,489,'contains',12,s.mute)
 s.card(x,516,336,116,'Evidence · '+evidence,['speaker / subject / source revision'])
 s.route([(x+168,698),(x+168,634)]);s.text(x+180,676,'derivedFrom',12,s.mute)
 s.card(x,700,336,116,'MemoryAssertion',[memory,'状态 / 有效期 / 反例 / 可撤销'])
s.text(76,873,'查询“家庭有什么约定”只沿家庭共享范围检索；memberOf 边不会让私人来源变为共享。',17,weight=500);s.save()

s=SVG('59b-revoke-cloud','50b / 云账号撤销 · 远端待重试','本应用停止使用账号后，远端撤销可能失败；保留状态与安全重试，不把本地删除凭据当远端撤销。');s.shell(title='授权记录')
x,y=s.modal('应用授权已撤销','家庭日历账号 · 来自「安排周末活动」',792,598)
s.pill(x+30,y+113,195,'本应用已停止使用账号');s.card(x+30,y+178,732,175,'远端撤销待重试',['暂时无法连接账号服务，尚未确认远端凭据已失效。','Dunlin C 不会继续使用这份授权。','你可以重试，或前往服务商的账号安全页面处理。'])
s.text(x+30,y+406,'已授权 2 天 · 应用撤销时间：14:32',14,s.mute);s.text(x+30,y+444,'已经同步到云端的内容不随撤销自动删除。',13,s.mute);s.btn(x+311,y+521,211,'打开账号安全页面');s.btn(x+536,y+521,226,'重试远端撤销',True,'58-permissions');s.save()

s=SVG('59c-revoke-local','50c / 对话授权撤销 · 本地已完成','本地应用租约已失效且无活动进程；历史文件修改不随权限撤销自动回退。');s.shell(title='授权记录')
x,y=s.modal('应用授权已撤销','项目命令执行 · 来自「完善配置页面」',792,530)
s.pill(x+30,y+113,164,'撤销已完成');s.card(x+30,y+178,732,146,'本次处理结果',['这份授权不能再启动新的命令。','没有仍在执行的关联进程，也无需额外系统操作。'])
s.text(x+30,y+373,'授权时长：8 分 03 秒 · 原总期限：15 分钟',14,s.mute);s.text(x+30,y+412,'已经修改的文件仍会保留。',13,s.mute);s.btn(x+588,y+453,174,'返回授权记录',True,'58-permissions');s.save()

s=SVG('59d-revoke-batch','50d / 批量撤销 · 分项处理结果','批量撤销立即阻止所有选定租约的新操作；各项 OS / 远端清理独立展示，不用一个成功覆盖失败。');s.shell(title='授权记录')
x,y=s.modal('3 份应用授权已撤销','系统与远端清理仍有 2 项需要处理。',828,650)
for i,(name,detail,action,link) in enumerate([
 ('项目命令执行','已完成 · 无活动进程','查看结果','59c-revoke-local'),
 ('系统管理操作','正在停止 · 等待系统撤销确认','继续处理','59-revoke-result'),
 ('家庭日历账号','远端待重试 · 本应用已停用','重试与详情','59b-revoke-cloud')]):
 yy=y+118+i*132;s.card(x+30,yy,768,111,name,[detail]);s.btn(x+617,yy+37,159,action,False,link)
s.text(x+30,y+548,'待处理状态会保留，关闭本页不会恢复授权。',14,s.mute);s.btn(x+625,y+577,173,'返回授权记录',True,'58-permissions');s.save()
