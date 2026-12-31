# V2 diagram and UI replacements. Drawing code only; no application implementation.
def board(slug,title,sub):
 s=SVG(slug,title,sub,'架构');s.rect(40,98,1360,830,'#FAFBFD',14);return s
s=board('00-architecture','软件架构 / Dunlin C 的共享能力底座','V2 提案：同一聊天跨模型、项目执行、多人记忆进入共享 Runtime；媒体与插件经平台端口接入。')
for x,w,t,ls in [(73,405,'macOS 原生界面',['SwiftUI / AppKit · 科技白 / 科技黑','项目树 · 聊天 · Diff · 命令 · 设置']), (503,405,'应用协调层',['Chat / Project / Run / Surface Coordinator','会话 owner 由可信宿主注入']), (933,405,'平台与凭据',['macOS：SQLite / Keychain / 文件书签','设备端：设备身份 / 本地或网关适配'])]:s.card(x,139,w,137,t,ls)
s.route([(478,207),(501,207)]);s.route([(706,276),(706,315)]);s.route([(933,207),(910,207)])
s.card(73,315,1265,115,'RuntimeBridge · 版本化 C 服务接口',['串行 worker / 回调值复制 / 原子取消 / runID + epoch；UI 不直接操作模型私有状态或会话文件','迁移期间兼容桥隐藏旧符号与旧文件名；所有产品名称、界面与新接口文档统一为 Dunlin C'])
s.route([(706,430),(706,467)])
for x,w,t,ls in [(73,405,'Conversation / Context',['模型无关消息 + 工具事实 + 检查点','同一事务提交；模型投影是派生缓存','ModelRouter / ContextProjector']), (503,405,'Agent / Project Tools',['复用 Loop / Protocol / Tool Pipeline','读写与 Patch · 路径与基线哈希校验','ExecService · 输出 / 退出 / unknown']), (933,405,'Identity / Memory / Skills',['principal / household / participant','证据 → 候选记忆 → 检索 → 修订','个人 / 共享 / 项目范围独立授权'])]:s.card(x,467,w,168,t,ls)
s.route([(276,635),(276,677)]);s.route([(706,635),(706,677)]);s.route([(1134,635),(1134,677)])
s.card(73,677,405,193,'MediaSession 端口 · 预留',['AI 实时语音 / 视频能力协商','AVFoundation → Provider Transport','仅转录 / 引用进入聊天与记忆','平台编解码与帧缓冲不进入微内核'])
s.card(503,677,405,193,'Node Host · 后续兼容运行',['固定 DSH / Cordis / 工具适配','RPC → C 执行准入与持久提交','进程取消 / dispose / 故障隔离','不承诺任意插件直接兼容'])
s.card(933,677,405,193,'UI 兼容层 · 后续安装启用',['原生贡献协议 + React 兼容容器','WKWebView + 固定 DSH slot runtime','深度聊天插件切换整个会话 surface','默认界面不依赖 Node 或插件'])
s.save()

s=board('01-use-cases','软件用例 / 本轮确认后的产品范围','首版项目允许修改与执行；跨模型继续同一聊天。虚线用例是媒体与插件的扩展阶段。')
s.rect(275,139,893,741,'#FFFFFF',15,'#DCE2EA');s.text(301,176,'Dunlin C',22,weight=600)
def actor2(x,y,t):
 s.a.append(f'<circle cx="{x}" cy="{y}" r="12" fill="none" stroke="#75869B" stroke-width="1.6"/>');s.line_(x,y+12,x,y+51,'#75869B');s.line_(x-22,y+27,x+22,y+27,'#75869B');s.line_(x,y+51,x-20,y+76,'#75869B');s.line_(x,y+51,x+20,y+76,'#75869B');s.text(x,y+104,t,14,anchor='middle')
def oval(x,y,t,sub='',future=False):
 s.a.append(f'<ellipse cx="{x}" cy="{y}" rx="183" ry="44" fill="'+('#F0F5FD' if future else '#F8FAFC')+'" stroke="#CCD6E2"'+(' stroke-dasharray="6 5"' if future else '')+'/>');s.text(x,y-3,t,16,anchor='middle');s.text(x,y+19,sub,12,s.mute,anchor='middle')
actor2(139,333,'当前用户');actor2(1287,288,'AI 服务');actor2(1287,548,'文件与进程');actor2(139,682,'插件作者 / 未来设备')
for y,t,sub in [(242,'聊天与切换模型','同一聊天 / 保留上下文 / 停止 / 恢复'),(373,'项目与聊天树','展开折叠 / 重命名 / 删除与清理'),(504,'文件编辑与命令','差异 / 审批 / 运行 / 输出 / 冲突'),(635,'个人记忆与配置','默认本机用户 / 可纠正 / 可忘记')]:oval(506,y,t,sub);s.line_(163,379,322,y,'#C3CDDA')
for y,t,sub in [(242,'请求与跨模型投影','文本 / 媒体引用 / 已执行工具事实'),(504,'执行受授权的操作','项目根 / 文件哈希 / 副作用记录')]:oval(951,y,t,sub)
s.route([(689,242),(765,242)]);s.line_(1134,242,1260,331,'#C3CDDA');s.route([(689,504),(765,504)]);s.line_(1134,504,1260,591,'#C3CDDA')
oval(506,787,'安装工具与界面插件','受支持兼容档位 / 卸载与恢复',True);oval(951,787,'语音与视频 AI 聊天','能力协商 / 发言人绑定 / 转录',True);s.line_(164,731,321,787,'#C3CDDA','6 5');s.save()

s=board('02-run-lifecycle','执行与提交 / 修改文件和命令都要有凭据','新设计把标准会话、工具效果与恢复检查点原子提交；超时或取消不等于撤销外部效果。')
steps=[('1','冻结本轮上下文','chatID / principal / project / profile / revision'),('2','生成工具提议','路径 / 命令 / 参数 / 预期文件哈希'),('3','校验与审批','权限只能保持或增强；已更改参数重新审批'),('4','持久化 pending','保存最终参数摘要，然后才允许执行'),('5','执行并观察','Patch 原子写入 / 子进程受管 / 真实输出'),('6','原子提交结果','会话 + 工具事实 + 检查点 + revision')]
for i,(n,t,b) in enumerate(steps):
 x=77+(i%2)*644;y=143+(i//2)*188;s.card(x,y,622,142,n+'  '+t,[b]);
 if i%2==0:s.route([(x+622,y+71),(x+642,y+71)])
 if i in [1,3]:s.route([(1043,y+142),(1043,y+165),(388,y+165),(388,y+186)])
s.card(77,748,622,128,'并发修改 → 冲突',['写前重新检查文件身份与哈希；不覆盖用户新改动。','回退也是一次新写入，需要重新校验；命令不承诺可回滚。'])
s.card(721,748,622,128,'执行状态未知 → 保留屏障',['取消 / 断连后效果不明，保持 pending / unknown。','切模型、删缓存或重启都不能绕过重复执行防护。'])
s.save()

s=board('03-components','目录与组件 / 原生客户端与可移植模块','产品统一命名 Dunlin C；本轮仅绘制设计。共享能力不依赖 SwiftUI、Node 或特定设备数据库。')
s.card(76,140,566,713,'macos/ · 原生客户端（计划）')
s.lines(101,209,['App/Scenes              窗口 / 设置','Features/Chat           聊天 / 媒体入口','Features/Projects       项目树 / Diff / 命令','Features/Settings       模型 / 记忆 / 皮肤','Packages/DunlinUI       原生主题与组件','Packages/RuntimeBridge  C 接口 / worker','Packages/PluginSurface  WKWebView / 原生贡献','Packages/MediaAdapter   麦克风 / 摄像头','BuildSupport            构建 / 签名 / 依赖','Tests                   UI / 接缝 / 行为','design                  本次评审稿'],16,'#43546A',47)
s.card(671,140,668,208,'共享 Runtime 服务（计划新增）',['ConversationStore / ContextProjector / ModelRouter','IdentityContext / MemoryStore / SkillRegistry','ProjectToolAdapter / ExecService / MediaSessionPort','微内核只提供 Scope / Service / Event，不承载业务库'])
s.card(671,376,668,208,'平台适配',['macOS：SQLite / Keychain / AVFoundation / Process','设备端 Linux：SQLite 或网关 / 音视频设备 / 身份适配','小设备：有界缓存 + 网关服务，不假定本地 Node/大数据库','服务不可用时明确降级，个人身份与访问约束不降级'])
s.card(671,612,668,241,'extensions/ · DSH 兼容子系统',['node-host/：固定 Cordis / 服务适配 / RPC','web-capsule/：固定 React / slots / store / renderer','native-adapters/：已适配的原生贡献协议','compatibility/：逐包版本、依赖、权限、已测场景','compat/：旧二进制接口保留在内部迁移层'])
s.save()

s=board('04-context-switch','同一聊天切模型 / 上下文属于聊天，不属于模型','完整记录始终保留。目标模型只接收兼容的请求投影；私有推理签名与厂商续接令牌不跨模型复制。')
s.card(76,143,1265,147,'ConversationStore · 共享且唯一的历史真源',['稳定 chatID / owner / project · 消息与附件引用 · 已执行工具与真实结果 · 记忆来源引用','一次事务：标准事件 + 工具状态 + 恢复检查点 + revision；活动回合的私有续接状态也须持久保存'])
s.route([(710,290),(710,329)])
s.card(76,329,604,204,'切换事务 · 当前回合结束后',['检查 idle / 无未决副作用 → 锁定 revision','校验目标服务 / 凭据 / 媒体能力 / 上下文预算','构建目标请求；不重跑历史工具、不发送测试请求','CAS 提交 active model + switch event；失败保持原状态'])
s.card(710,329,631,204,'ContextProjector · 可解释的请求视图',['标准 user / assistant / tool facts → 目标协议','工具调用和结果成对；附件按能力转换或明确阻止','窗口不足：展示摘要范围与遗漏项，由用户确认','原文不丢失；小窗口不意味着清空或新开聊天'])
s.route([(377,533),(377,582)]);s.route([(1026,533),(1026,582)])
s.card(76,582,604,154,'模型请求投影 / 活动续接状态',['已结束回合：按标准记录重建目标模型的请求投影','活动回合：私有续接状态随 checkpoint 保存并绑定原模型','必要续接状态缺失时报恢复错误，不静默重发'])
s.card(710,582,631,154,'切换失败 / 历史执行未知',['保留聊天、草稿与当前模型；显示具体能力冲突','pending / unknown 不被切换清除；不自动回退重发'])
s.rect(76,773,1265,102,'#F0F4FA',12);s.text(100,808,'迁移：完整旧快照 → 影子导入 → 对照 → 原子切换新格式',19,weight=600);s.text(100,843,'不同模型已有的独立旧历史不自动混合；旧文件与回滚入口保留，展示投影不能作为完整迁移源。',14,s.mute);s.save()

s=board('05-household-memory','越用越懂你们 / 以身份和证据为边界的记忆模块','当前 Mac 自动绑定本机用户；未来设备端注入家庭成员身份。未确定说话者时，不归入某个成员的个人印象。')
for x,t,ls in [(76,'可信身份输入',['macOS：稳定 local principal UUID','设备端：household / member / participant','身份由宿主确认，不能由模型文本指定']), (504,'观察与历史',['已提交聊天 / 明确反馈 / 工具结果','sourceID / speaker / 时间 / 可见范围','媒体默认只取选定转录，不存原始录音']), (932,'候选与审核',['事实 / 偏好 / 暂定印象分开','置信度、反例、有效期与修订','技能草稿需校验，不自动扩大权限'])]:s.card(x,145,404,170,t,ls)
s.route([(480,230),(502,230)]);s.route([(908,230),(930,230)]);s.route([(1134,315),(1134,339),(278,339),(278,362)]);s.route([(706,339),(706,362)]);s.route([(1134,339),(1134,362)]);s.text(76,343,'按主体与范围路由',12,'#63758B')
for x,t,ls in [(76,'成员 A · 私有',['偏好 / 事实 / 可撤销的印象','默认仅 A 的允许会话可检索']), (504,'成员 B · 私有',['独立记忆与来源集合','不能由家庭共享范围反向读取']), (932,'家庭共享 / 项目 / 通用技能',['共享条目需要明确作用域','私人事实不得混入可共享 Skill'])]:s.card(x,362,404,150,t,ls)
s.route([(278,512),(278,553),(706,553),(706,593)]);s.route([(706,512),(706,593)]);s.route([(1134,512),(1134,553),(706,553)])
s.card(76,593,1260,129,'检索边界：先授权过滤，再检索 / 排序 / 注入',['IdentityContext + visibility ACL + project → 允许集合 → 相关记忆与 Skill 引用 → 本轮上下文','默认 agent 有明确 owner；多人会话按参与者可见交集与显式共享策略，不把所有人的记忆合并。'])
s.card(76,761,604,119,'纠正 / 忘记 / 删除来源',['来源失效 → 索引撤销 → 派生印象重算或移除','聊天删除可默认同步移除仅来自该聊天的记忆'])
s.card(710,761,626,119,'C 接口可移植 · 平台存储可替换',['MemoryStore / IdentityProvider / SkillRegistry','macOS 与设备端适配；无 UI 也必须执行身份隔离'])
s.save()

s=board('06-plugin-ui','DSH 插件如何接入 / Node 与 UI 运行时缺一不可','固定 rc.3 的 UI 使用 React + Cordis slots；任意 React 插件不能自动翻译为 SwiftUI。兼容性需逐包验证。')
s.card(76,141,1265,112,'Dunlin C 原生外壳',['侧栏 / 项目 / 聊天生命周期 / 审批 / 皮肤 / 身份由宿主控制；插件通过注册点贡献能力。'])
s.route([(278,253),(278,291)]);s.route([(706,253),(706,291)]);s.route([(1134,253),(1134,291)])
s.card(76,291,404,217,'A · 原生贡献适配',['已适配插件 → 声明式贡献协议','命令 / 工具卡 / 设置 / 侧栏项','SwiftUI 渲染，跟随内置主题','这是 Dunlin C 适配层，','不是 DSH React 的自动兼容'])
s.card(504,291,404,217,'B · React 兼容容器',['WKWebView + 固定 DSH renderer','单套 React / Cordis / store / slots','保留组件、回调和作用域生命周期','面板可独立；深度聊天插件须','切换完整 conversation surface'])
s.card(932,291,404,217,'C · 明确不兼容',['任意替换原生窗口与 root','未经适配的 Electron / native addon','绕过宿主权限直接访问主进程','安装前显示缺失依赖与原因','不把加载成功等同功能通过'])
s.route([(278,508),(278,551)]);s.route([(706,508),(706,551)])
s.card(76,551,1260,132,'宿主 Bridge Broker · 唯一能力出口',['会话 DTO / DSH wire projection ↔ 固定 Node Host / Cordis 服务 ↔ C Loop / Memory / Project Tools','校验 surfaceID + pluginID + principal + scope + epoch；服务请求仍进入 C 的准入、审批和持久提交'])
s.card(76,726,604,151,'真实插槽样例 → 计划适配',['cot-translation：reasoning.body → 会话兼容容器','claude-code-mods：input.dock → 会话兼容容器','单插件跨多个插槽共享同一容器和运行时'])
s.card(710,726,626,151,'失效与卸载',['取消注册 / dispose / 终止订阅 / 清理专属缓存','受影响区域恢复原生；保留标准聊天与工具事实','同一 JS 容器是同一信任域；跨用户切换销毁重建'])
s.save()

s=board('07-media-ports','语音与视频 AI 聊天 / 预留独立媒体会话端口','接口预留，不在本轮实现。语音、视频输入、视频输出分别协商；连接成功不代表服务具备全部能力。')
s.card(76,141,404,170,'平台采集与播放',['macOS：AVFoundation / Audio Engine','设备端：摄像头 / 麦克风 / 播放器适配','权限 / 静音 / 摄像头开关 / 设备丢失'])
s.card(504,141,404,170,'MediaSessionCoordinator',['建立 / 连接 / 监听 / 播放 / 打断','trackID / speaker binding / timestamp','有界队列、背压、丢帧与取消'])
s.card(932,141,404,170,'Realtime Provider Adapter',['独立能力清单与短期凭据','WebRTC 或服务商 WebSocket 协议','ASR → 文本模型 → TTS 可作降级链'])
s.route([(480,226),(502,226)]);s.route([(908,226),(930,226)])
s.card(76,363,1260,147,'与文本 Agent 的边界',['原始 PCM / 编码帧走媒体数据面；不经 JSON 工具事件逐帧传输，不写入微内核。','最终转录、用户选定帧、回答与时间引用 → ContentPart → ConversationStore → 受范围约束的 Memory。','实时服务发起工具调用 → 同一 Tool Broker / C Loop；不能绕过项目审批与副作用账本。'])
s.route([(706,311),(706,361)]);s.route([(706,510),(706,560)])
s.card(76,560,604,171,'未来家庭场景',['principal / participant 与媒体 track 分开','未知说话者保持临时、不写个人印象','多成员场景只使用允许共享的信息','默认不留存音视频；留存需单独选项'])
s.card(710,560,626,171,'断连与切换',['静音立即停止上行；断线停止自动重发音频','打断播报与取消工具执行是两个状态','切文本保留已提交转录；重连创建新 media epoch','视频输出不支持时显示 AI 状态，不伪造视频'])
s.text(76,805,'语音入口 / 视频入口 / 设备与权限 / 实时服务选择 / 连接与断开 / 文本回退',19,weight=600);s.text(76,846,'UI 页面体现预留位置；实际启用必须先验证服务商和设备能力。',15,s.mute);s.save()

s=board('08-delete-lifecycle','删除项目内聊天 / 同时清理有归属的缓存','删除任何聊天都可用；不会删除用户项目文件。缓存按引用归属回收，已运行命令的外部效果不随聊天消失。')
for i,(t,ls) in enumerate([('1  阻止新写入',['标记 deleting / 拒绝新回合准入','取消后允许既有 writer 提交最终状态']),('2  删除事务',['writer 排空后撤销内容 / 投影 / 索引','保留必要执行凭据；写 GC 清单']),('3  按归属回收',['独占附件 / 临时目录 / UI 缓存','共享 blob 只在无引用时释放'])]):
 x=76+i*428;s.card(x,153,404,184,t,ls)
 if i<2:s.route([(x+404,245),(x+426,245)])
s.card(76,389,604,193,'可以清理',['聊天消息与模型请求投影','独占附件副本、预览缩略图、临时输出','插件 conversation cache / 失效向量索引','仅由这段聊天生成的记忆来源（默认联动）'])
s.card(710,389,626,193,'不会跟着删除',['项目源文件、用户选择的原始附件','共享缓存、其他聊天仍引用的内容','已发生的命令效果、外部服务端记录','独立保存的 Skill：先失效来源/人工核查'])
s.card(76,630,1260,172,'崩溃恢复 / unknown / 记忆来源',['删除可幂等恢复；拒绝新准入与 UI 更新，仍接受既有 writer 的最终 checkpoint / effect receipt。','unknown 的最小去重与审计凭据按保留策略隔离，防止清理后重放；不会继续作为聊天或记忆内容检索。','若用户选择保留已保存记忆，必须显示“独立记忆仍保留”；彻底忘记则使来源与所有可回收派生内容失效。'])
s.text(76,859,'项目聊天树的“⋯”菜单直接提供「删除聊天并清理…」，不需要先归档。',17,weight=600);s.save()

# Same conversation model switch replaces V1's new-chat approach.
s=SVG('13-model-switch','04 / 切换模型 · 同一聊天继续','保留聊天 ID、消息、工具事实和附件；切换前检查目标能力。无法承载的上下文明确提示，不静默清空。');s.shell(selected='chat',title='完善配置页面',project=True)
x,y=s.modal('切换模型，继续这段聊天','聊天记录和已执行操作将完整保留。',720,590)
for i,(name,detail) in enumerate([('本地 Qwen','当前模型 · 本地服务'),('远程助手','目标模型 · Responses · 已验证连接')]):
 yy=y+123+i*76;s.rect(x+30,yy,660,63,s.panel,8);s.text(x+49,yy+27,name,16,weight=500);s.text(x+49,yy+49,detail,12,s.mute)
s.rect(x+30,y+297,660,119,'#EEF4FE',10);s.text(x+49,y+330,'上下文检查通过',17,'#326AA8',600);s.lines(x+49,y+361,['将保留 18 条消息、2 次文件修改记录与 1 次命令结果。','服务商专属的续接状态不会传给另一家服务商。'],14,'#536D8B',27);s.text(x+30,y+456,'切换只影响下一回合；不会重跑历史工具。',13,s.mute);s.btn(x+360,y+520,120,'取消',False,'18-project-chat');s.btn(x+494,y+520,196,'切换并继续聊天',True,'18-project-chat');s.save()

def workbench(slug,title,dark=False):
 s=SVG(slug,title,'原生默认皮肤，无需 DSH 插件。项目支持编辑与命令；侧栏项目聊天可折叠，菜单可直接删除。',dark=dark);s.shell(selected='chat',title='Dunlin C / 完善配置页面',project=True);s.line_(1055,162,1055,928)
 s.rect(590,198,417,74,s.panel,13);s.lines(610,229,['把设置页的保存按钮改成主按钮，','然后运行界面检查。'],16,step=27)
 s.text(329,329,'Dunlin C',16,weight=600);s.lines(329,370,['已调整保存按钮样式，正在检查受影响的页面。','这次修改只涉及设置页组件。'],16,step=31)
 s.rect(329,442,678,92,s.panel,11,s.line);s.icon(347,463,'file');s.text(376,478,'SettingsView.swift',15,weight=500);s.text(376,510,'已修改   +8  −3',13,'#59A7FF' if dark else '#3275C3');s.btn(865,466,120,'查看差异',False,'40-file-diff')
 s.rect(329,556,678,155,s.panel,11,s.line);s.text(350,587,'命令',13,s.mute);s.pill(856,572,126,'已完成 · exit 0','#203248' if dark else '#EAF2FF','#7EB6FF' if dark else '#326AA8');s.text(350,624,'swift test --filter Settings',14,mono=True);s.text(350,657,'3 项检查通过，0 项失败。',14);s.text(350,687,'示例运行结果',11,s.mute)
 s.composer(x=329,y=758,w=678,project=True)
 s.text(1080,199,'工作区',16,weight=600);s.text(1080,242,'文件变更  1',13,s.mute);s.icon(1080,265,'file');s.text(1107,280,'SettingsView.swift',14);s.text(1107,306,'+8  −3',12,'#59A7FF' if dark else '#3275C3');s.line_(1080,342,1374,342);s.text(1080,378,'执行环境',14,weight=600);s.text(1080,414,'本地 Mac · 当前项目',13,s.mute);s.text(1080,451,'命令需要审批',13,s.mute);s.btn(1080,482,292,'权限与命令策略',False,'41-command-approval');s.line_(1080,553,1374,553);s.text(1080,590,'上下文',14,weight=600);s.text(1080,626,'项目指令 · 2 个固定资料',13,s.mute);s.btn(1080,653,292,'查看上下文',False,'38-project-context');s.text(1080,766,'当前模型',12,s.mute);s.link('13-model-switch',lambda:s.text(1080,799,'本地 Qwen  ▾',15));s.text(1080,838,'切换后保留本段聊天',12,s.mute);s.save()
workbench('18-project-chat','09 / 项目工作台 · 科技白')
workbench('30-dark-chat','21 / 项目工作台 · 科技黑',True)

s=SVG('21-settings-general','12 / 设置 · 通用与原生皮肤','科技白和科技黑随应用内置，不依赖扩展；主题插件安装后可以贡献皮肤，但不能移除内置恢复选项。');s.settings('general','通用','外观、输入与显示偏好。')
rows=[('外观','科技白  ▾','科技白 / 科技黑 / 跟随系统'),('语言','简体中文  ▾','界面文案统一为 Dunlin C'),('发送消息','Enter 发送  ▾','Shift + Enter 始终换行'),('字号','标准  ▾','同时调整聊天正文和代码块'),('显示公开推理摘要','toggle','仅展示模型实际返回的公开内容'),('完成时通知','toggle','仅在应用不在前台时提示')]
for i,(name,value,help_) in enumerate(rows):
 yy=267+i*94;s.text(355,yy,name,16,weight=500);s.text(355,yy+27,help_,13,s.mute)
 if value=='toggle':s.toggle(1276,yy-14)
 else:s.btn(1120,yy-22,193,value,False,'45-themes' if i==0 else None)
 s.line_(355,yy+55,1343,yy+55)
s.text(355,883,'更改已保存',13,'#3275C3');s.text(1343,883,'Dunlin C · 版本与诊断信息…',13,s.mute,anchor='end');s.save()

s=SVG('27-extensions','18 / 扩展 · 后续插件管理','兼容档位展示可接入的方式与缺口；图中是设计示例，不代表这些插件已经在 Dunlin C 验证通过。');s.settings('extensions','扩展','工具、界面与皮肤分别声明能力；安装前查看兼容报告。');s.pill(355,260,168,'兼容层 · 计划实现')
for i,(name,kind,desc) in enumerate([('Todo 工具','Node 工具适配','工具注册 / 配置 / 会话状态 · 待集成验证'),('思考摘要翻译','React 会话容器','cot-translation · reasoning.body · 待适配'),('输入停靠区','React 会话容器','claude-code-mods · input.dock · 待适配')]):
 yy=313+i*151;s.card(355,yy,988,128,name,[desc]);s.pill(604,yy+16,182,kind);s.btn(1170,yy+45,145,'兼容详情',False,'43-plugin-compat')
s.btn(355,811,190,'界面扩展示意',False,'44-plugin-surface');s.text(355,885,'未安装插件时使用原生聊天与内置黑白皮肤。',13,s.mute);s.save()

s=SVG('31-organize','22 / 删除项目聊天 · 清理缓存','项目内任何聊天都可直接删除。默认清理独占缓存与仅来自本聊天的记忆，保留项目文件及共享引用。');s.shell(selected='chat',title='Dunlin C / 讨论模型接入',project=True)
x,y=s.modal('删除聊天并清理？','「讨论模型接入」 · Dunlin C 项目',744,636)
s.rect(x+30,y+106,684,167,s.panel,10)
for i,t in enumerate(['聊天消息与搜索索引','本聊天专属附件、预览和模型缓存','仅来自这段聊天的记忆与派生印象']):s.icon(x+48,y+126+i*46,'check','#007AFF');s.text(x+82,y+142+i*46,t,15)
s.text(x+30,y+310,'预计释放 12.4 MB',17,weight=600);s.text(x+30,y+340,'统计为示例；正式版本在删除前计算独占数据。',12,s.mute);s.lines(x+30,y+392,['项目中的文件与命令已产生的效果不会被撤销。','被其他聊天引用的缓存会保留；正在运行的操作需要先停止。','如果保留已保存记忆，应单独取消该项并查看保留内容。'],14,s.mute,29);s.btn(x+380,y+563,130,'取消',False,'15-project-home');s.btn(x+524,y+563,190,'删除并清理',True,'15-project-home');s.save()

s=SVG('40-file-diff','31 / 文件差异 · 写入与冲突','显示文件修改状态、真实差异与回退入口；写前或回退前文件已变化时拒绝覆盖，提供冲突处理。');s.shell(selected='chat',title='Dunlin C / 文件变更',project=True)
s.text(326,211,'SettingsView.swift',20,weight=600);s.pill(555,191,114,'已写入 +8 −3');s.btn(1112,185,126,'在编辑器打开');s.btn(1250,185,120,'回退此修改')
s.rect(326,245,1044,418,s.panel,10,s.line)
code=[('  41','struct SettingsActions: View {',''),('  42','    var body: some View {',''),('− 43','        Button("保存") { save() }','del'),('+ 43','        Button("保存更改") { save() }','add'),('+ 44','            .buttonStyle(.borderedProminent)','add'),('+ 45','            .keyboardShortcut(.defaultAction)','add'),('  46','    }',''),('  47','}','')]
for i,(num,code_,kind) in enumerate(code):
 yy=289+i*43
 if kind:s.rect(327,yy-25,1042,40,'#EAF3FE' if kind=='add' else '#FFF0EE')
 s.text(346,yy,num,13,s.mute,mono=True);s.text(409,yy,code_,15,mono=True)
s.rect(326,700,1044,104,'#FFF6E8',10);s.text(349,733,'冲突状态示例',16,'#946C2E',600);s.text(349,767,'文件在预览后被外部编辑。重新加载并比较后，才能应用或回退。',14,'#946C2E');s.btn(1183,733,165,'重新加载差异');s.link('18-project-chat',lambda:s.text(326,867,'‹  返回聊天',14));s.save()

s=SVG('41-command-approval','32 / 命令执行审批','显示完整命令、工作目录与范围；此处是应用策略，目录本身不构成系统级沙箱。');s.shell(selected='chat',title='Dunlin C / 等待命令审批',project=True)
x,y=s.modal('允许运行这个命令？','这次运行可能写入项目的构建缓存。',760,626)
s.text(x+30,y+118,'工作目录',13,s.mute);s.text(x+30,y+149,'~/workspace/dunlin-c/macos',15,mono=True);s.text(x+30,y+194,'命令',13,s.mute);s.rect(x+30,y+209,700,75,s.panel,9);s.text(x+48,y+254,'swift test --filter Settings',17,mono=True);s.lines(x+30,y+328,['申请能力：启动本地进程、读取源码、写入构建输出。','授权仅用于这一次命令及当前参数。','停止进程可能留下已写入文件，不会自动回滚。'],15,s.mute,32)
s.pill(x+30,y+447,209,'等待审批 · 未开始执行','#FFF3DF','#946C2E');s.btn(x+378,y+550,140,'拒绝',False,'18-project-chat');s.btn(x+532,y+550,198,'允许这一次',True,'18-project-chat');s.save()

s=SVG('42-project-tree','33 / 项目聊天树 · 展开、折叠与删除','折叠状态按项目持久保存；展开不改变模型上下文。运行中的聊天状态在折叠后仍可提示。');s.shell(selected='projects',title='项目与聊天',project=True)
s.text(347,232,'项目里的每段聊天，都可独立管理。',28,weight=600);s.lines(347,281,['点击项目左侧箭头展开或折叠；点击聊天旁的菜单可删除和清理。','聊天删除无需先归档，项目文件不随聊天删除。'],16,s.mute,29)
for x,t,expanded in [(347,'展开',True),(860,'折叠',False)]:
 s.rect(x,371,479,344,s.panel,14,s.line);s.text(x+26,411,t,15,s.mute);s.text(x+28,464,'⌄' if expanded else '›',20);s.icon(x+53,446,'folder');s.text(x+84,464,'Dunlin C',18,weight=600)
 if expanded:
  for i,name in enumerate(['完善配置页面','梳理运行时职责','讨论模型接入']):s.text(x+66,521+i*49,name,16);s.link('31-organize',lambda i=i,x=x:s.text(x+438,521+i*49,'⋯',20,s.mute))
 else:s.pill(x+320,443,124,'1 段正在运行');s.text(x+29,535,'3 段聊天已折叠',14,s.mute)
s.btn(347,776,196,'查看删除与清理',False,'31-organize');s.save()

s=SVG('43-plugin-compat','34 / 插件兼容报告 · 三种 UI 接入档位','这是可审阅的兼容计划，不是“全部 DSH 插件即装即用”的承诺。依赖或权限缺失应阻止启用。');s.settings('extensions','插件兼容详情','思考摘要翻译 · cot-translation · 固定 DSH rc.3 参考')
s.pill(355,260,192,'需要 React 会话容器');s.card(355,310,988,162,'界面贡献',['替换 conversation.chat.reasoning.body。','需要 remote.cotTranslation / configForms / locale，以及共享 React/Cordis store。','同时贡献 plugins.bundle.config；设置与会话共用 capsule，或由明确原生适配替代。'])
s.card(355,500,988,153,'不能自动适配的情况',['插件要求替换全局 root、Electron API 或未提供的后端服务时，标记不兼容。','原生贡献只对明确移植过的插件开放，不尝试把任意 React 组件转成 SwiftUI。'])
s.text(355,698,'验证状态',14,s.mute);s.text(355,732,'未验证 · 设计阶段',19,weight=600);s.text(355,767,'后续需验证装载、slot 生命周期、主题、跨身份隔离与卸载回退。',14,s.mute);s.btn(1157,821,186,'查看集成界面',False,'44-plugin-surface');s.save()

s=SVG('44-plugin-surface','35 / 安装界面插件后 · 会话兼容容器','蓝色边框标示设计中的 Web 会话 surface；其内使用固定 React 运行时。默认无插件时仍是纯原生页面。');s.shell(selected='chat',title='Dunlin C / 插件会话示意',project=True)
s.rect(312,185,1059,700,'#F7FAFF',12,'#93BFFF',2);s.pill(333,204,330,'DSH conversation surface · 兼容容器');s.text(1335,223,'插件示意 / 未验证',12,s.mute,anchor='end')
s.rect(755,274,567,75,'#EEF1F5',12);s.text(777,319,'解释一下这个修改为什么能保持配置一致。',16);s.text(352,410,'Dunlin C',17,weight=600);s.rect(352,439,971,106,'#EDF4FF',10);s.text(375,474,'⌄  思考摘要 · 已翻译',15,'#326AA8',600);s.text(375,509,'这块内容由 reasoning.body 插槽的插件组件呈现。',14,'#536D8B');s.lines(352,595,['配置提交会使用同一份不可变快照。','任何组件读取到的都是同一个已确认的修订。'],17,step=32)
s.rect(352,687,971,55,'#FFFFFF',9,'#D9E4F4');s.text(373,721,'输入停靠区插件  ·  待办 3  ·  上下文检查',14,'#536D8B');s.rect(352,755,971,94,'#FFFFFF',14,'#D5DFEC');s.text(374,792,'继续讨论…',16,s.mute);s.text(374,827,'本地 Qwen  ▾     项目协作',13,s.mute);s.circle(1290,818,17,s.ink);s.text(1290,824,'↑',18,s.bg,anchor='middle');s.save()

s=SVG('45-themes','36 / 默认皮肤 · 科技白与科技黑','两套主题内置并离线可用；共享布局、字体与交互，插件主题卸载后可恢复内置主题。');s.settings('general','外观','无需安装任何扩展，就能使用完整的白色与黑色界面。')
for x,t,dark in [(355,'科技白',False),(864,'科技黑',True)]:
 bg='#101113' if dark else '#FFFFFF';pan='#1B1D21' if dark else '#F5F6F8';ink='#F4F5F7' if dark else '#202124';line='#30343C' if dark else '#E3E6EB'
 s.rect(x,278,479,343,bg,13,line);s.rect(x,278,115,343,pan,13);s.text(x+15,314,'Dunlin C',13,ink,600);s.text(x+15,355,'＋ 新聊天',12,ink);s.text(x+15,400,'⌄  项目',12,ink);s.text(x+29,430,'完善页面',11,ink);s.rect(x+192,340,249,49,pan,8);s.text(x+211,371,'继续把想法做出来。',12,ink);s.text(x+142,435,'Dunlin C',13,ink,600);s.text(x+142,470,'可以，我们从这里继续。',12,ink);s.rect(x+141,538,306,59,pan,10,line);s.text(x+159,570,'发送消息…',12,'#8D95A2');s.text(x+13,661,t,21,weight=600);s.btn(x,688,479,'使用这个主题',dark,'30-dark-chat' if dark else '18-project-chat')
s.text(355,800,'强调色使用系统蓝；材质、边界与对比度不依赖插件 CSS。',15,s.mute);s.text(355,839,'可选择跟随系统；插件只能在声明的主题能力范围内贡献样式。',14,s.mute);s.save()

s=SVG('46-media-settings','37 / 语音视频入口 · 服务能力预留','预留 AI 实时对话入口、设备选择和服务适配；无兼容服务时入口不可启动，不能用普通模型 API 假装视频通话。');s.settings('media','语音与视频','接口预留 · 后续能力接入后启用')
s.field(355,274,988,'实时 AI 服务','尚未配置支持实时对话的服务  ▾');s.field(355,374,462,'麦克风','Mac 内置麦克风  ▾');s.field(849,374,494,'摄像头','Mac 内置摄像头  ▾');s.text(355,473,'服务能力',17,weight=600)
for i,(t,v) in enumerate([('实时语音输入 / 播放','未验证'),('视频输入 / AI 看见画面','未验证'),('AI 视频输出','按服务商单独验证'),('文本回退','保留已提交转录')]):
 yy=516+i*56;s.text(375,yy,t,15);s.text(1318,yy,v,14,s.mute,anchor='end');s.line_(355,yy+19,1343,yy+19)
s.text(355,782,'开始前申请麦克风或摄像头权限；默认不保留原始音视频。',14,s.mute);s.btn(1142,831,201,'查看通话界面示意',False,'47-media-call');s.save()

s=SVG('47-media-call','38 / AI 语音与视频通话 · 后续状态稿','视频开关只控制上行画面；视频输出取决于 AI 服务能力。退出后转录可进入同一聊天，未确认发言人不写个人记忆。',dark=True);s.shell(selected='chat',title='Dunlin C / AI 通话示意',project=True)
s.rect(321,192,1044,530,'#151820',16,'#303643');s.pill(343,213,160,'后续接口 · 状态示意','#263445','#99C7FF');s.text(843,340,'Dunlin C',28,weight=600,anchor='middle');s.circle(843,430,54,'#263F65');s.circle(843,430,32,'#5B9BF0');s.text(843,537,'正在聆听…',22,anchor='middle');s.text(843,576,'AI 未提供视频输出 · 当前显示通话状态',13,s.mute,anchor='middle')
s.rect(1141,530,199,164,'#252B36',12);s.icon(1229,568,'video','#AAB5C7');s.text(1240,624,'本机画面预览',13,'#CAD4E2',anchor='middle');s.text(1240,652,'摄像头已关闭',12,s.mute,anchor='middle');s.rect(321,741,1044,75,'#1B1D21',12);s.text(343,772,'实时转录',12,s.mute);s.text(343,798,'“我们继续聊刚才那个项目。”',17)
s.btn(522,846,138,'静音');s.btn(674,846,156,'开启摄像头');s.btn(844,846,154,'回到文字');s.rect(1012,846,154,38,'#BD3B44',9);s.text(1089,870,'结束通话',14,'#FFFFFF',500,anchor='middle');s.save()

s=SVG('48-model-context-limit','39 / 换模型时上下文不足','完整聊天保留；需要摘要时展示来源和范围。未确认前不提交切换、不把遗漏冒充已传给目标模型。');s.shell(selected='chat',title='Dunlin C / 切换模型',project=True)
x,y=s.modal('目标模型无法直接接收全部上下文','当前聊天包含较长记录和一张图片。',736,609);s.rect(x+30,y+111,676,143,'#FFF6E8',10);s.text(x+48,y+146,'需要你选择上下文处理方式',17,'#946C2E',600);s.lines(x+48,y+183,['文字历史：早期 32 条可生成带来源的摘要，原文继续保留。','图片：目标模型不支持；需要转为你确认的文字描述，或选其他模型。'],14,'#946C2E',31);s.btn(x+30,y+285,220,'查看摘要与原文范围');s.btn(x+264,y+285,220,'查看图片替代描述');s.text(x+30,y+374,'不会重新执行历史命令；未决操作仍阻止切换。',14,s.mute);s.text(x+30,y+415,'你也可以继续使用当前模型。',14,s.mute);s.btn(x+348,y+532,130,'取消切换',False,'18-project-chat');s.btn(x+492,y+532,214,'确认处理后继续',True,'13-model-switch');s.save()

s=SVG('49-memory-controls','40 / 记忆控制 · 默认本机用户','不要求首版加入家庭账户界面；后台有稳定 owner。用户仍能查看、更正或忘记自己的记忆，并控制聊天删除的联动范围。');s.settings('memory','记忆与个性化','当前使用本机用户的记忆；模型切换不会改变你的身份。')
s.card(355,266,988,108,'本机用户',['此身份由应用创建并持续保存，不依赖模型配置或服务商账户。']);s.text(355,425,'保存的记忆',18,weight=600)
for i,(t,source,state) in enumerate([('偏好简短、先给结论的回答','本人说明 · 来自「产品方向」','已确认'),('通常希望先审阅设计，再开始开发','系统推测 · 依据 3 次反馈','待确认')]):
 yy=454+i*135;s.card(355,yy,988,112,t,[source]);s.pill(1050,yy+16,100,state);s.btn(1175,yy+52,143,'更正 / 忘记');s.btn(1050,yy+52,100,'确认') if i==1 else None
s.text(355,771,'印象是可撤销的概括，不会作为新的事实证据反复强化。',14,s.mute);s.text(355,811,'家庭成员管理由未来设备端的身份适配界面提供，底层范围隔离从第一版建立。',13,s.mute);s.save()
