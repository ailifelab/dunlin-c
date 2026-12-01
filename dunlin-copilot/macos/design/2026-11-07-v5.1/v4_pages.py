# -*- coding: utf-8 -*-
# V4 design-only boards. All runtime values and progress shown are illustrative.
def section(s,y,title):s.text(375,y,title,16,weight=600)
def formrow(s,y,label,value,help_='',href=None,w=968):
 s.rect(355,y,w,65,s.bg,0);s.text(375,y+25,label,14,weight=500)
 if help_:s.text(375,y+49,help_,12,s.mute)
 if value in ['开启','关闭']:s.toggle(1266,y+18,value=='开启')
 elif href:s.link(href,lambda:s.text(1303,y+28,value,14,'#007AFF',anchor='end'))
 else:s.text(1303,y+28,value,14,s.mute,anchor='end')
 s.line_(375,y+64,1303,y+64)
def banner(s,y,title,body,warning=False):
 s.rect(355,y,968,91,'#FFF5E5' if warning else '#EAF2FC',12)
 s.text(376,y+31,title,16,'#98662F' if warning else '#2C639D',600)
 s.text(376,y+61,body,13,'#806C53' if warning else '#5E7795')

def modern_workbench(slug,title,dark=False):
 s=SVG(slug,title,'V4 材质示意：侧栏与工具栏用 Liquid Glass，内容面稳定不透；实施时采用系统组件。',dark=dark);s.shell(selected='chat',title='完善配置页面',project=True)
 s.line_(1083,162,1083,928);s.text(1110,207,'更改',15,weight=600);s.text(1350,207,'1 个文件',12,s.mute,anchor='end')
 s.icon(1110,241,'file');s.text(1140,257,'SettingsView.swift',13);s.text(1140,283,'+8  −3',12,'#007AFF');s.line_(1110,321,1374,321)
 s.text(1110,360,'本次作业',14,weight=600);s.text(1110,394,'修改设置页按钮',13,s.mute);s.text(1110,427,'验证页面行为',13,s.mute);s.btn(1110,469,260,'查看全部差异…',False,'40-file-diff')
 s.text(1110,563,'上下文',14,weight=600);s.text(1110,599,'输入估算 18.2K / 20K',13,s.mute);s.rect(1110,621,260,5,s.line,2);s.rect(1110,621,237,5,'#007AFF',2);s.link('79-compaction-review',lambda:s.text(1110,663,'查看压缩记录…',13,'#007AFF'))
 s.text(1110,757,'模型与预算',12,s.mute);s.link('75-model-budget',lambda:s.text(1110,790,'本地模型 · 32K  ▾',14));s.text(1110,829,'换模型保留这段聊天',12,s.mute)
 s.rect(574,206,448,76,s.panel,15);s.lines(596,237,['把设置页的保存按钮改成主按钮，','然后运行界面检查。'],16,step=27)
 s.text(333,339,'Dunlin C',14,weight=600);s.lines(333,386,['已调整保存按钮的层级。','设置内容保持稳定底色，主要动作集中在页面右下。'],17,step=32)
 s.rect(333,488,689,91,s.panel,12);s.icon(351,510,'file');s.text(382,526,'SettingsView.swift',14,weight=500);s.text(382,553,'已修改  +8  −3',12,s.mute);s.btn(867,514,132,'查看差异',False,'40-file-diff')
 s.icon(348,617,'check','#2D9759');s.text(382,633,'检查已完成',14,weight=500);s.text(382,662,'3 项通过 · 示例运行结果',13,s.mute)
 s.composer(x=333,y=748,w=689,project=True,placeholder='继续检查其他设置项。');s.text(333,905,'附件与截图  /  Skills、授权与协作  /  语音、视频',11,s.mute);s.save()
modern_workbench('18-project-chat','09 / 项目工作台 · 科技白')
modern_workbench('30-dark-chat','21 / 项目工作台 · 科技黑',True)

s=SVG('21-settings-general','12 / 设置 · 原生分组与系统行为','独立设置窗口，⌘, 打开；恢复上次面板。表单内容不使用玻璃底，主次由分组、对齐和控件样式区分。');s.settings('general','通用','为日常聊天设置默认行为。')
section(s,281,'外观与显示');formrow(s,303,'外观','跟随系统  ▾','科技白与科技黑随应用内置。','45-themes');formrow(s,368,'文字大小','标准  ▾');formrow(s,433,'语言','简体中文  ▾')
section(s,555,'输入与通知');formrow(s,578,'发送消息','Return 发送  ▾','Shift + Return 换行；输入法候选确认不会发送。');formrow(s,643,'完成时通知','开启','应用不在前台时提醒。');formrow(s,708,'显示公开推理摘要','开启','仅显示服务商返回的可展示内容。')
s.text(375,844,'设置更改自动保存。系统透明度、对比度与动态效果设置会自动遵循。',13,s.mute);s.save()

s=SVG('24-models','15 / 模型 · 能力与上下文预算','模型能力、用户预算和输出上限分列；推荐值带来源状态，不把目录猜测写成已经验证的模型上限。');s.settings('models','模型','配置用于聊天的模型，以及每次请求可使用的上下文。')
s.btn(1178,258,145,'添加模型…',True,'75-model-budget');s.text(375,283,'已配置模型',16,weight=600)
s.rect(355,322,968,42,'#EAEDF2',9)
for x,l in [(375,'模型'),(714,'服务商'),(920,'上下文预算'),(1119,'能力状态')]:s.text(x,348,l,12,s.mute,600)
for i,(name,prov,budget,state,href) in enumerate([('本地模型','本机服务','32K / 128K','已确认配置','75-model-budget'),('远程助手','云端服务','64K / 128K','目录已核验','75-model-budget'),('自定义模型','自建服务','待配置','能力待确认','76-model-unknown')]):
 yy=364+i*76;s.rect(355,yy,968,76,s.bg if i%2==0 else '#F0F2F5');s.link(href,lambda yy=yy,name=name:s.text(375,yy+32,name,15,weight=500));s.text(714,yy+32,prov,13,s.mute);s.text(920,yy+32,budget,13);s.text(1119,yy+32,state,12,s.mute);s.text(1302,yy+32,'›',18,s.mute,anchor='end')
s.text(375,657,'默认模型',14,weight=500);s.text(1303,657,'本地模型  ▾',14,s.mute,anchor='end');s.line_(375,682,1303,682)
s.link('77-compaction-settings',lambda:s.text(375,741,'达到预算时如何压缩上下文…',14,'#007AFF'));s.text(375,785,'修改默认值影响后续回合；正在运行的回合保持原配置。',13,s.mute);s.save()

def market(slug,title,mode):
 s=SVG(slug,title,'DSH 安装准入由兼容服务判断；禁用按钮不含安装链接，查看详情仍可用。所有包名和状态均为设计示例。');s.settings('store','插件商城','选择工具、界面和皮肤扩展。')
 s.text(375,278,'全部',14,s.mute);s.text(448,278,'原生',14,s.mute);s.pill(511,258,76,'DSH');s.link({'off':'68-compat-off','ready':'70-compat-ready','old':'71-compat-outdated'}[mode],lambda:s.text(1303,278,'兼容环境…',13,'#007AFF',anchor='end'))
 if mode=='off':banner(s,310,'DSH 兼容尚未开启','启用并检查兼容环境后，才能安装 DSH 插件。')
 elif mode=='old':banner(s,310,'兼容环境版本过低','DSH 安装已暂停。升级前会显示受影响插件与回退方案。',True)
 else:banner(s,310,'DSH 兼容环境已就绪','环境满足要求；每个插件仍会单独检查版本、平台与所需服务。')
 rows=[('思考摘要翻译','会话界面 · TypeScript','兼容'),('任务清单','工具插件 · TypeScript','兼容'),('窗口布局增强','需要未提供的窗口接口','不兼容')]
 for i,(name,detail,compat) in enumerate(rows):
  yy=430+i*116;s.rect(355,yy,968,104,s.bg,10,s.line);s.text(375,yy+30,name,16,weight=600);s.text(375,yy+57,detail,13,s.mute)
  if compat=='不兼容':s.text(375,yy+83,'⚠  不兼容：需要移植窗口接口',12,'#A46B2D')
  elif mode!='ready':s.text(375,yy+83,'兼容环境未就绪',12,s.mute)
  else:s.text(375,yy+83,'兼容检查通过 · 示例',12,'#2D9759')
  s.btn(1062,yy+36,108,'详情…',False,['83-dsh-cot-detail','84-dsh-todo-detail','85-dsh-window-detail'][i]);s.btn(1184,yy+36,117,'安装',mode=='ready' and compat=='兼容',None,disabled=mode!='ready' or compat!='兼容')
 if mode=='off':s.btn(1123,828,200,'开启 DSH 兼容…',True,'68-compat-off')
 elif mode=='old':s.btn(1123,828,200,'检查升级影响…',True,'72-compat-upgrade')
 s.save()
market('56-plugin-market','47 / DSH 插件商城 · 默认不可安装','off')
market('56b-plugin-market-ready','47b / DSH 插件商城 · 环境就绪','ready')
market('56c-plugin-market-old','47c / DSH 插件商城 · 版本过低','old')

s=SVG('68-compat-off','59 / DSH 兼容环境 · 默认关闭','明确手动启用；检测到 Node 不等于完整兼容环境已就绪。未开启时不能通过商城或其他接口安装 DSH 包。');s.settings('compat','DSH 兼容环境','可选功能，用于运行经过适配的 DSH 插件。')
formrow(s,279,'启用 DSH 兼容','','开启后检查现有环境，仅下载缺失的受支持组件。');s.toggle(1266,298,False)
banner(s,380,'当前状态：未开启','普通聊天、项目操作和内置功能可以正常使用。')
section(s,533,'启用时会发生什么')
for i,t in enumerate(['检查本机是否已有完整、受支持的兼容环境。','满足要求时直接复用；缺失组件时自动下载并验证。','准备完成后允许安装兼容插件，插件仍可单独开关。']):s.text(375,579+i*48,str(i+1)+'  '+t,14)
s.text(375,775,'环境保存在应用专用目录；不会替换系统已有的 Node。',13,s.mute);s.btn(1090,827,233,'开启并准备兼容环境',True,'68b-compat-detection');s.save()

s=SVG('69-compat-download','60 / 准备兼容环境 · 检测与下载','用户开启后自动检查与补齐依赖；组件先暂存、校验和试启动，再原子启用，不开放半安装状态。');s.settings('compat','DSH 兼容环境','正在准备，只需在首次启用或更新时完成。')
section(s,288,'正在下载缺少的组件')
for i,(label,status) in enumerate([('检查系统与已有环境','已完成'),('下载兼容组件','进行中'),('验证完整性与版本','等待'),('启动检查','等待')]):formrow(s,320+i*76,label,status)
s.rect(375,679,928,7,'#DEE4EC',3);s.rect(375,679,557,7,'#007AFF',3);s.text(375,723,'60% · 示例进度',13,s.mute);s.text(1303,723,'准备完成前，DSH 插件仍不可安装。',13,s.mute,anchor='end')
s.btn(1093,822,108,'取消',False,'68-compat-off');s.btn(1215,822,108,'暂停');s.link('69b-compat-download-failed',lambda:s.text(375,846,'查看下载失败状态示例',12,s.mute));s.save()

s=SVG('69b-compat-download-failed','60b / 兼容环境准备失败','下载、摘要校验或试启动失败均不开放安装；重试仅复用已验证内容，不运行不完整的环境。');s.settings('compat','DSH 兼容环境','尚未启用完成。')
banner(s,284,'下载未完成','网络连接已中断；已验证的下载内容可以保留后重试。',True)
formrow(s,428,'环境状态','不可用');formrow(s,493,'DSH 插件安装','已暂停');formrow(s,558,'普通聊天与项目','可继续使用')
s.btn(1046,778,130,'取消启用',False,'68-compat-off');s.btn(1190,778,133,'重试下载',True,'69-compat-download');s.text(375,847,'若完整性校验失败，将丢弃该组件并重新下载。',13,s.mute);s.save()

s=SVG('70-compat-ready','61 / 兼容环境就绪 · 复用已有组件','现有完整环境通过版本、来源、平台与能力握手后直接复用；不是只检查 PATH 中的 Node 版本。');s.settings('compat','DSH 兼容环境','已开启，可安装兼容的 DSH 插件。')
formrow(s,279,'启用 DSH 兼容','','停用会先停止接收新调用，并保留插件配置。');s.toggle(1266,298,True)
banner(s,380,'已复用现有兼容环境','检测到完整且受支持的环境，本次无需下载。')
for i,(label,value) in enumerate([('来源','用户选择的已有环境'),('兼容基线','DSH rc.3 · 固定依赖'),('版本与服务检查','通过'),('插件状态','2 个可用 · 1 个不兼容')]):formrow(s,514+i*65,label,value)
s.btn(375,827,178,'检查更新…');s.btn(1134,827,189,'浏览 DSH 插件',True,'56b-plugin-market-ready');s.save()

s=SVG('71-compat-outdated','62 / 兼容环境版本过低','版本不满足当前兼容包要求时安装入口关闭；缺少版本声明不能视为验证通过。');s.settings('compat','DSH 兼容环境','检测到现有环境，但它尚不满足当前要求。')
banner(s,279,'需要更新兼容环境','DSH 插件暂时不能安装。升级前请检查已安装插件的影响。',True)
formrow(s,423,'检测结果','引擎版本过低');formrow(s,488,'现有环境','保留，不自动覆盖');formrow(s,553,'建议方式','准备独立的新环境，再切换')
s.text(375,707,'升级可能导致部分插件无法使用。原环境与插件状态将用于回退。',14,s.mute)
s.btn(1072,819,112,'稍后',False,'56c-plugin-market-old');s.btn(1198,819,125,'查看影响…',True,'72-compat-upgrade');s.save()

s=SVG('72-compat-upgrade','63 / 升级影响 · 版本、插件与回退','示例：由版本过低状态进入；取消或失败仍回原版本过低状态，不伪报就绪。具体清单由实际检测提供。');s.settings('compat','升级兼容环境','保留现有环境，准备一套独立的新环境。')
s.text(375,276,'组件版本 · 当前 → 目标（示例）',16,weight=600)
for i,(a,b) in enumerate([('Node','22.18.0 → 22.19.0'),('DSH / 固定 Cordis','rc.3 / 4.0.5 → rc.3 / 4.0.5'),('包管理器','pnpm 10.x → 11.28.5')]):formrow(s,293+i*65,a,b)
s.text(375,518,'升级后有 2 个插件暂不可用',16,'#98662F',600)
for i,(name,status) in enumerate([('任务清单','可继续使用'),('思考摘要翻译','待验证 · 验证前停用'),('窗口布局增强','缺少接口 · 保持停用')]):
 yy=543+i*47;s.text(375,yy+24,name,14);s.text(1303,yy+24,status,13,s.mute,anchor='end');s.line_(375,yy+37,1303,yy+37)
s.text(375,735,'迁移与回退',15,weight=600);s.lines(375,768,['核心聊天不迁移；插件状态使用副本，旧环境与原状态保留。','构建脚本和插件已产生的外部效果无法靠切回旧环境撤销。'],13,s.mute,27)
s.btn(1054,845,118,'取消',False,'71-compat-outdated');s.btn(1186,845,137,'升级并验证',True,'69c-compat-upgrading');s.save()

s=SVG('27-extensions','18 / 插件管理 · 状态、问题与依赖','列表显示不兼容与自动禁用原因；插件自身异常进入隔离状态，普通业务失败不被误判为插件崩溃。');s.settings('extensions','插件','管理当前身份启用的扩展。')
s.btn(1173,259,150,'浏览商店…',True,'56-plugin-market');s.text(375,282,'已安装插件',16,weight=600)
s.rect(355,321,968,39,'#EAEDF2',8)
for x,t in [(375,'名称'),(711,'运行方式'),(908,'状态'),(1259,'启用')]:s.text(x,347,t,12,s.mute,600)
for i,(name,kind,status,on) in enumerate([('任务清单','原生工具','可用',True),('思考摘要翻译','DSH / React','⚠  因错误已自动停用',False),('窗口布局增强','DSH / 窗口','⚠  不兼容：缺少接口',False)]):
 yy=360+i*102;s.rect(355,yy,968,102,s.bg);s.text(375,yy+35,name,15,weight=500);s.text(711,yy+35,kind,13,s.mute);s.text(908,yy+35,status,12,'#9A652D' if i else '#2D9759');
 if i==0:s.toggle(1266,yy+20,on)
 elif i==1:s.btn(1192,yy+53,111,'恢复检查…',False,'73-plugin-disabled')
 else:s.btn(1192,yy+53,111,'不可启用',False,None,disabled=True)
 if i==1:s.link('74-plugin-log',lambda yy=yy:s.text(908,yy+72,'查看错误日志…',13,'#007AFF'))
 if i==2:s.link('43-plugin-compat',lambda yy=yy:s.text(908,yy+72,'查看不兼容原因…',13,'#007AFF'))
 s.line_(375,yy+101,1303,yy+101)
s.text(375,734,'被自动停用的插件不会在重启后反复自动运行。',13,s.mute);s.link('70-compat-ready',lambda:s.text(375,780,'管理 DSH 兼容环境…',14,'#007AFF'));s.save()

s=SVG('73-plugin-disabled','64 / 插件出错 · 自动停用与通知','捕获到插件异常后阻止新调用，保留已发生工具的结算状态，错误日志绑定插件版本与故障编号。');s.settings('extensions','思考摘要翻译','DSH 插件 · 示例故障状态')
banner(s,278,'已自动停用，避免继续出错','该插件发生未处理异常。聊天记录已保留，当前区域恢复原生界面。',True)
for i,(a,b) in enumerate([('故障编号','EXT-1042 · 示例'),('发生时间','今天 14:32'),('影响范围','思考摘要显示区域'),('运行结果','无未决工具操作')]):formrow(s,421+i*65,a,b)
s.text(375,742,'修复或更新后，可以手动检查并重新启用。',14,s.mute)
s.btn(375,817,170,'查看错误日志…',False,'74-plugin-log');s.btn(1118,817,205,'检查并重新启用…');s.save()

s=SVG('74-plugin-log','65 / 插件日志 · 故障可追溯','默认日志脱敏；记录包摘要、宿主版本、操作与错误，不记录密钥或完整对话。导出前预览。');s.settings('extensions','错误日志','思考摘要翻译 · EXT-1042')
for i,(a,b) in enumerate([('插件版本','示例版本 · 固定包摘要'),('兼容环境','DSH rc.3 · 当前环境'),('处理结果','已停用 · 等待手动恢复')]):formrow(s,274+i*65,a,b)
s.rect(355,508,968,228,'#20252D',12);s.lines(377,546,['14:32:08  plugin.activation  started','14:32:09  render.reasoning  unhandled exception','          TypeError: renderer returned invalid content','14:32:09  circuit-breaker   disabled package','14:32:09  native-surface    restored'],14,'#D6E2F3',34,400)
s.text(375,784,'以上为设计示例日志，未发生实际插件执行。',12,s.mute);s.btn(1137,830,186,'预览并导出日志…');s.save()

s=SVG('75-model-budget','66 / 模型配置 · 有边界的上下文滑条','示例模型能力已确认：总窗口 128K。滑条上限取模型与部署约束；预算涵盖输入、输出及安全余量。');s.settings('models','本地模型','模型配置 · 上下文与输出')
formrow(s,267,'能力来源','已核验的部署配置','示例：总窗口 128K，最大输出 16K。');formrow(s,332,'推荐上下文预算','32K','建议值兼顾日常对话开销；可在能力范围内调整。')
section(s,450,'上下文预算');s.rect(1129,423,194,38,s.bg,8,s.line);s.text(1303,448,'32,768 tokens',16,weight=500,anchor='end')
s.rect(375,481,928,6,'#DCE1E8',3);s.rect(375,481,133,6,'#007AFF',3);s.circle(508,484,10,'#FFFFFF');s.circle(508,484,7,'#007AFF')
s.text(375,520,'最小 16K',12,s.mute);s.text(508,520,'建议 32K',12,'#007AFF',anchor='middle');s.text(1303,520,'最大 128K',12,s.mute,anchor='end')
formrow(s,557,'最大输出','8K  ▾','调整输出预留后，会重新计算上下文可用范围。')
s.rect(355,653,968,100,s.bg,12,s.line);s.text(375,685,'当前预算分配',15,weight=600);s.text(375,721,'输入可用约 20K  +  输出预留 8K  +  安全余量 4K  =  32K',14,s.mute)
s.link('77-compaction-settings',lambda:s.text(375,797,'超过输入预算时：语义摘要 + 保留近期轮次…',13,'#007AFF'));s.btn(1171,842,152,'保存',True,'24-models');s.save()

s=SVG('76-model-unknown','67 / 模型能力未知 · 不伪造滑条范围','能力不明时不能声称限制可靠；等待服务探测或用户提供可信部署上限，禁止无界滑条与猜测最大值。');s.settings('models','自定义模型','先确认服务能力，再设置上下文预算。')
banner(s,278,'尚未确认模型窗口','当前服务未提供可信上限。不能使用“最大上下文”或自动推荐值。',True)
formrow(s,420,'模型标识','custom-model');formrow(s,485,'总窗口上限','待确认');formrow(s,550,'输出上限','待确认')
s.rect(375,675,928,6,'#E1E4E9',3);s.circle(375,678,9,'#B5BBC4');s.text(375,717,'上下文滑条暂不可用',13,s.mute)
s.btn(845,820,215,'填写部署能力…');s.btn(1074,820,249,'重新检查服务能力',True);s.text(375,847,'手动填写值会标记来源，尚未验证时不会显示为已确认能力。',12,s.mute);s.save()

s=SVG('77-compaction-settings','68 / 上下文压缩 · 统一配置','一个主策略，辅助阶段单独列出；内置策略不依赖 DSH。语义压缩可能遗漏细节，原文保留不等于模型自动记得。');s.settings('context','上下文压缩','控制达到请求预算时如何整理历史。')
formrow(s,273,'自动压缩','开启','按当前模型预算计算触发点；不覆盖原始聊天记录。')
formrow(s,354,'默认策略','语义摘要 + 近期原文  ▾','建议 · 内置策略，由已配置模型生成摘要。','78-compaction-strategies')
formrow(s,419,'摘要使用的模型','跟随当前模型  ▾','需要一次额外模型请求，可能产生费用。')
formrow(s,484,'触发与保留','按模型自动建议  ▾','保留完整近期轮次与工具配对；小窗口自动调整余量。')
section(s,606,'辅助阶段');formrow(s,628,'缩短过长工具输出','开启','保留头尾和来源，原始结果仍在记录中。');formrow(s,693,'移除历史图片内容','关闭','开启前单独说明哪些画面不再进入模型上下文。')
s.link('79-compaction-review',lambda:s.text(375,809,'查看压缩记录与来源…',13,'#007AFF'));s.btn(1114,834,209,'管理压缩策略…',False,'78-compaction-strategies');s.save()

s=SVG('78-compaction-strategies','69 / 压缩策略 · 内置、下载与依赖','可安装策略作为受控扩展，输出候选方案，由 C 验证提交；不允许直接修改聊天真源或权限。');s.settings('context','压缩策略','选择适合当前平台的策略，查看依赖与信息损失。')
for i,(name,detail,tag,action,disabled) in enumerate([
 ('语义摘要 + 近期原文','内置 · 保留近期细节，旧历史生成摘要','当前使用','已选用',True),
 ('完整轮次保留','内置 · 不调用模型，较早轮次不再送入请求','轻量','选用',False),
 ('DSH 压缩适配','需 DSH 兼容环境 · 固定版本策略桥','依赖未开启','安装',True),
 ('LLMLingua-2','Python + 模型权重 · 文本压缩效果需专项验证','实验性','查看详情',False)]):
  yy=270+i*130;s.rect(355,yy,968,115,s.bg,10,s.line);s.text(375,yy+31,name,16,weight=600);s.text(375,yy+62,detail,13,s.mute);s.text(375,yy+91,tag,12,'#647F9D');s.btn(1177,yy+40,126,action,False,'82-compaction-install' if i==3 else None,disabled=disabled)
s.text(375,846,'策略切换从下一安全边界生效；已保存的摘要仍保留其来源和版本。',13,s.mute);s.save()

s=SVG('82-compaction-install','73 / 安装压缩策略 · 依赖与适用范围','LLMLingua-2 是可选外部 Python 策略候选，代码与权重分别核对许可；不能标为纯 C 或 ESP32 本地能力。');s.settings('context','LLMLingua-2','外部压缩策略 · 实验性适配提案')
banner(s,277,'适合评估，不作为默认策略','中文、代码、工具调用与目标模型的保真效果需要单独验证。',True)
for i,(a,b,h) in enumerate([('执行环境','独立 Python 宿主','不会嵌入 C 核心。'),('运行依赖','PyTorch / 模型权重','安装前检查空间、内存与平台支持。'),('内容访问','选定的历史文本片段','按当前身份和来源权限授权。'),('安装来源','统一策略目录','固定包版本、摘要与实际权重许可。')]):formrow(s,414+i*71,a,b,h)
s.text(375,759,'安装后保持停用；你可以手动选用，并随时回到内置策略。',14,s.mute)
s.btn(1051,831,117,'取消',False,'78-compaction-strategies');s.btn(1182,831,141,'安装与准备…',True);s.save()

s=SVG('79-compaction-review','70 / 压缩记录 · 查看来源与效果','展示实际测量/估算标签；减少 token 数不等于保真证明。恢复原文要重新验证目标模型能否容纳。');s.shell(title='完善配置页面 / 上下文',project=True)
s.text(335,217,'上下文记录',24,weight=600);s.text(335,254,'第 3 次整理 · 今天 14:26 · 语义摘要 + 近期原文',13,s.mute)
for x,n,sub in [(335,'28.1K','整理前 · 估算'),(672,'17.6K','整理后 · 估算'),(1009,'8 轮','保留近期原文')]:s.card(x,301,314,125,n,[sub])
s.text(335,479,'摘要覆盖的内容',17,weight=600);s.rect(335,504,988,132,s.panel,11);s.lines(355,540,['保留了当前目标、已确认的配置选择、已完成的修改与待解决的问题。','摘要覆盖第 1–12 轮；工具效果与恢复检查点仍独立保存。','摘要可能遗漏细节，可以查看原文并选择重新纳入。'],15,s.mute,32)
s.btn(335,678,174,'查看源聊天…');s.btn(523,678,213,'重新纳入所选原文…');s.link('77-compaction-settings',lambda:s.text(335,797,'更改默认压缩策略…',14,'#007AFF'));s.text(335,858,'重新纳入不是恢复按钮：系统先检查预算，容纳不下时会提示换模型或缩小范围。',13,s.mute);s.save()

s=SVG('80-compaction-progress','71 / 正在整理上下文','达到阈值后在请求边界整理；消息草稿保留，未完成压缩不会替换当前上下文。');s.shell(title='完善配置页面',project=True);s.composer(x=333,y=748,w=689,project=True,disabled=True)
s.text(335,283,'正在整理较早的聊天…',24,weight=600);s.text(335,328,'保留近期轮次，把较早内容整理成带来源的摘要。',16,s.mute)
s.rect(335,386,988,6,'#E0E5EC',3);s.rect(335,386,572,6,'#007AFF',3);s.text(335,435,'正在等待摘要模型返回',13,s.mute);s.btn(1184,417,139,'取消整理',False,'81b-compaction-cancelled')
s.rect(335,521,988,107,s.panel,12);s.text(355,556,'本次原始聊天不会被删除',17,weight=600);s.text(355,592,'摘要通过预算、来源和工具配对检查后，才用于下一次请求。',14,s.mute);s.save()

s=SVG('81-compaction-failed','72 / 压缩失败 · 保留上下文与草稿','空摘要、截断、未缩小、权限/版本变化或仍超预算都不能报成功；不静默删历史或改用其他服务商。');s.shell(title='完善配置页面',project=True);s.composer(x=333,y=748,w=689,project=True,disabled=True)
s.text(335,281,'上下文尚未整理完成',24,weight=600);s.text(335,326,'摘要返回不完整，当前请求仍超过预算。',16,s.mute)
s.rect(335,378,988,154,'#FFF5E5',12);s.text(355,415,'聊天记录和草稿已保留',18,'#926330',600);s.lines(355,454,['这次未采用不完整的摘要，也没有重新执行历史工具。','可以重试、选择更大窗口的模型，或手动选择保留的轮次。'],14,'#806C53',29)
s.btn(335,589,135,'重试整理',True,'80-compaction-progress');s.btn(484,589,155,'换模型…',False,'13-model-switch');s.btn(653,589,210,'选择保留的内容…',False,'79-compaction-review');s.save()

# Model advanced settings link to the exact budget page.
s=SVG('34-model-advanced','25 / 模型高级设置 · 能力与请求分开','输出限制和上下文窗口不是同一个值；采样、上下文预算、压缩策略各自配置。');s.settings('models','模型高级设置','本地模型 · 修改默认请求参数')
formrow(s,279,'上下文预算','32K / 最大 128K  ›','当前能力来源已确认；可在有效范围内调整。','75-model-budget');formrow(s,344,'最大输出','8K  ▾');formrow(s,409,'温度','服务商默认  ▾');formrow(s,474,'推理强度','服务商默认  ▾');formrow(s,539,'上下文压缩','跟随全局策略  ›','','77-compaction-settings')
s.text(375,707,'不支持的参数不会发送。保存后从下一回合生效。',13,s.mute);s.btn(1179,812,144,'保存',True,'24-models');s.save()

s=SVG('50-identities','41 / 身份切换 · 个人与家庭','桌面仅使用 Dunlin C 产品名称；通用身份能力仍可由其他客户端通过可信接口接入。');s.settings('identity','身份与家庭','每个身份有独立聊天、偏好与授权。')
for i,(name,sub,letter) in enumerate([('陈舟','个人空间 · 正在使用','陈'),('林岚','个人空间','林'),('我们的家','家庭共享空间','家')]):
 yy=282+i*127;s.rect(355,yy,968,105,s.bg,12,s.line);s.circle(400,yy+51,25,['#DFEAFB','#E9E2F6','#E1EFE8'][i]);s.text(400,yy+59,letter,21,'#62758E',500,anchor='middle');s.text(448,yy+39,name,17,weight=600);s.text(448,yy+70,sub,13,s.mute);s.btn(1169,yy+35,132,'当前身份' if i==0 else '切换…',False,'65-identity-transition',disabled=i==0)
s.btn(355,721,178,'添加身份…');s.text(375,831,'家庭空间只使用明确共享的聊天和资料；不会自动合并个人记忆。',13,s.mute);s.save()

diagram('09g-compat-lifecycle','DSH 兼容 / 手动启用与独立环境生命周期','Compatibility Manager 是独立可选模块；环境就绪与逐插件兼容是两级条件。关闭时核心聊天无需任何 JS 引擎。',[
 ('OFF · 默认关闭',['desiredEnabled=false；拒绝 DSH 安装','商城安装按钮不可用，详情仍可查看','原生能力 / 内置压缩策略继续工作','开启动作授权检测及缺失组件下载']),
 ('PROBING → READY / MISSING',['检查完整环境、版本、平台与来源','满足时复用，不重复下载组件','仅有 Node 不等于 DSH 环境就绪','缺失组件暂存下载、校验、试启动']),
 ('OUTDATED → UPGRADE REVIEW',['版本过低保持安装屏障','展示插件影响、依赖变化与恢复点','不覆盖用户系统引擎；新旧环境并存','确认升级后才下载与切换']),
 ('每插件能力与安装准入',['enabled + healthy + supported env','固定 DSH/Cordis/服务/UI/平台检查','不兼容在列表旁显示具体原因','无声明 ≠ 通过验证；不提供一键绕过']),
 ('FAULT → QUARANTINED',['插件异常立即停新调用并主动禁用','依赖方显示不可用，原生 UI 接管','日志标包摘要 / 宿主 / 关联故障 ID','未知效果仍结算；不自动重跑']),
 ('停用 / 升级 / 回退边界',['独立 supervisor、环境与包仓库','排空或隔离运行，允许最终效果回执','故障不归因时隔离整个宿主','回退环境不撤销外部工具效果'])])

diagram('09h-context-pipeline','上下文预算与压缩 / C 基础能力，策略可替换','无损文件编码不会减少模型输入 token；语义摘要与选择历史是另一条有信息损失的处理链。',[
 ('能力 → 有效预算',['模型总窗口 / 输入上限 / 输出上限','与部署限制取交集，绑定能力来源','用户预算不能超过已确认上限','未知上限不显示伪造的最大滑条']),
 ('预算预留与测量',['输入 + 输出预留 + 安全余量 ≤ 预算','系统指令 / 工具 schema / 媒体也计入','优先协议 tokenizer，估算明确标注','推荐值自适应模型，非统一固定值']),
 ('ContextCompactor · C 契约',['plan / measure / validate / commit','候选只含可压缩的已闭合历史区间','策略不能直接写会话或执行工具','摘要来源 / 内容 hash / 策略版本']),
 ('策略分级',['轻量 C：保留完整近期轮次 / 裁剪','桌面 C：模型摘要 + 近期原文','外部可选：LLMLingua / DSH 适配','数据发送范围和运行依赖先声明']),
 ('验证与提交',['不切断工具配对，不改 pending 状态','空 / 截断 / 未缩小 / 越权 → 失败','来源 revision / epoch / CAS 重验','标准原文保留，投影事务切换']),
 ('失败与可移植性',['预算仍不够则暂停并提供选择','只在确有进展时有限重试，不重放工具','ESP32 可只编入 C 轻量策略','存储 codec 独立，不宣称 token 压缩'])])

diagram('09i-module-boundaries','模块解耦 / 最小核心与可选桌面能力','共享基础以 C API 定义；DSH 兼容模块可整块移除，不影响聊天、身份、预算和内置压缩。',[
 ('可移植 C 基础',['kernel / versioned service contracts','Conversation + ContextBudget + TokenMeter','ContextCompactor strategy port / cancellation','小设备选择有界策略，能力缺失明确返回']),
 ('Desktop C 服务包',['Graph / RAG / Memory / Skills / Grants','AgentSupervisor / Coordination / Media','完整事务和持久历史按平台提供','本功能包仍只面向三桌面平台']),
 ('DSH Compatibility 独立包',['CompatibilityManager / environment manifest','固定 Node + Cordis + service adapters','React capsule / token/theme adapters','独立数据目录、升级、日志、禁用状态']),
 ('依赖方向',['客户端 → C 服务接口','DSH/Python adapter → C broker API','C 基础不 include DSH 类型或 JS 运行时','SDK与协议 DTO 版本化，不传语言对象']),
 ('能力发现与安装',['独立 capability manifest / health state','插件依赖不可用时可解释地拒绝','移植时更换宿主，保留策略契约','不把 UI Toggle 当唯一安装检查']),
 ('存储 / 模型 / 压缩分离',['BlobCodec：LZ4 / heatshrink 等候选','ContextCompactor：语义与历史选择','Tokenizer/provider：能力与 token 计数','性能/压缩比/保真分别测试，不混称'])])

s=board('09j-native-ui','原生设计与可访问性 / 导航、内容和动作各有层级','依据 Apple HIG 与 macOS 26/27 设计更新。SVG 仅模拟材质；实际折射、动画和无障碍行为交给系统。')
s.card(76,144,604,174,'导航与控制层',['贴边侧栏 / 选中半粗 / 分组 toolbar','Liquid Glass regular，减少零散描边按钮','可溢出工具项；键盘和菜单栏提供同一操作'])
s.card(710,144,626,174,'内容与设置层',['聊天、代码、Diff 使用稳定底色','独立设置窗口：Form / Section / Table','主操作集中，危险动作不设 Return 默认'])
for x,label,fill,stroke in [(76,'普通','#FFFFFF','#D6DCE5'),(250,'悬停','#F1F5FB','#D6DCE5'),(424,'按下','#DCE8F8','#C8D5E6'),(598,'键盘焦点','#FFFFFF','#007AFF'),(772,'禁用','#ECEEF1','#ECEEF1')]:
 s.rect(x,378,152,85,fill,14,stroke,3 if label=='键盘焦点' else 1);s.text(x+76,429,label,16,'#A0A6AE' if label=='禁用' else '#2B3544',500,anchor='middle')
s.rect(946,378,390,85,'#FFFFFF',14,'#8A96A6',2);s.text(1141,429,'降低透明度 · 不透明底色',16,'#2B3544',500,anchor='middle')
s.card(76,526,604,193,'布局行为',['普通 / 悬停 / 按下 / 焦点 / 禁用分开','名称、错误和状态不只靠颜色表达','窄窗口：收起检查器，次要操作进菜单','中文输入法、VoiceOver 与键盘顺序需实测'])
s.card(710,526,626,193,'系统与可用性',['macOS 26 基线，27 使用已公开的原生改进','系统降低透明度 / 提高对比度自动生效','降低动态效果时不依赖玻璃动画传达状态','系统组件与 availability 在实际 SDK 验证'])
s.text(76,825,'科技白 / 科技黑只是外观名称；不另造一套系统透明度或可访问性设置。',18,weight=500);s.save()

s=SVG('68b-compat-detection','59b / 检测已有环境 · 复用分支','单一已验证托管环境可自动复用；多个候选或手选外部来源时展示路径与版本。缺件走下载，过低走升级预览。');s.settings('compat','选择兼容环境','检测完成，发现一套完整的受支持环境。')
banner(s,278,'这套环境可以直接使用','版本、来源与服务检查通过，无需重复下载。')
for i,(a,b) in enumerate([('环境位置','应用专用目录 / DSH / stable'),('Node','22.19.0'),('DSH / 固定 Cordis','rc.3 / 4.0.5'),('包管理器','pnpm 11.28.5'),('来源与完整性','已验证')]):formrow(s,407+i*65,a,b)
s.btn(375,806,180,'选择其他位置…');s.btn(1112,806,211,'复用并开启',True,'70-compat-ready')
s.link('69-compat-download',lambda:s.text(375,883,'缺少组件时：自动进入下载流程',12,s.mute));s.link('71-compat-outdated',lambda:s.text(1303,883,'版本过低时：查看升级影响',12,s.mute,anchor='end'));s.save()

s=SVG('69c-compat-upgrading','60c / 升级进行中 · 保留原环境','此示例从旧版不满足要求状态进入；取消或失败恢复进入前状态。新环境就绪前不开放 DSH 安装。');s.settings('compat','正在升级兼容环境','新环境使用独立目录，原环境仍然保留。')
for i,(a,b) in enumerate([('原环境','版本过低 · 已保留'),('新环境下载','进行中'),('完整性与兼容检查','等待'),('插件状态副本检查','等待')]):formrow(s,280+i*76,a,b)
s.rect(375,636,928,7,'#DDE4EC',3);s.rect(375,636,440,7,'#007AFF',3);s.text(375,679,'示例进度 · 仍不可安装 DSH 插件',13,s.mute)
s.btn(1165,801,158,'取消本次升级',False,'71-compat-outdated');s.link('69d-compat-upgrade-failed',lambda:s.text(375,848,'查看升级失败状态示例',12,s.mute));s.save()

s=SVG('69d-compat-upgrade-failed','60d / 升级失败 · 不改变原状态','新环境验证失败不接管 activeEnvironment；旧版过低仍过低，不能显示已就绪，也不误删原环境。');s.settings('compat','升级未完成','新环境启动检查失败，未进行切换。')
banner(s,278,'原环境和插件配置已保留','原环境仍不满足当前要求，DSH 安装继续暂停。',True)
formrow(s,423,'原环境状态','版本过低 · 未改变');formrow(s,488,'新环境状态','验证失败 · 未启用');formrow(s,553,'插件数据','原状态未覆盖')
s.text(375,718,'可以重试升级，或返回查看原环境。普通聊天仍可使用。',14,s.mute)
s.btn(979,820,172,'返回原环境',False,'71-compat-outdated');s.btn(1165,820,158,'重试升级',True,'69c-compat-upgrading');s.save()

s=SVG('81b-compaction-cancelled','72b / 已取消整理 · 原请求仍可用','取消与摘要失败分开；此示例仍在硬预算内，因此恢复原投影与发送，不强制用户压缩或换模型。');s.shell(title='完善配置页面',project=True)
s.text(335,282,'已取消上下文整理',24,weight=600);s.text(335,327,'原有上下文仍在当前预算内，可以继续聊天。',16,s.mute)
s.rect(335,381,988,134,s.panel,12);s.lines(355,420,['没有采用这次生成的摘要，聊天和草稿已保留。','已发起的摘要请求可能产生费用，可在用量记录中查看。'],15,s.mute,34)
s.btn(335,574,172,'返回聊天',True,'18-project-chat');s.link('77-compaction-settings',lambda:s.text(531,597,'更改整理策略…',14,'#007AFF'));s.composer(x=333,y=748,w=689,project=True,placeholder='继续刚才的讨论。');s.save()

for slug,title,name,summary,requirement,compatible in [
 ('83-dsh-cot-detail','74 / DSH 详情 · 思考摘要翻译','思考摘要翻译','翻译已返回的公开推理摘要。','需要 React 会话容器、配置表单和对应后台服务。',True),
 ('84-dsh-todo-detail','75 / DSH 详情 · 任务清单','任务清单','给项目对话提供任务列表工具。','需要受支持的 DSH 工具服务与存储适配。',True),
 ('85-dsh-window-detail','76 / DSH 详情 · 窗口布局增强','窗口布局增强','尝试贡献窗口布局和装饰。','需要当前未提供的原生窗口接管接口。',False)]:
 s=SVG(slug,title,'只读兼容详情，不提供绕过商城安装屏障的动作；此页不复用 Skill 安装详情。');s.settings('store',name,'DSH 插件 · 兼容详情示例')
 banner(s,278,'支持的适配档位' if compatible else '当前不兼容',summary,not compatible)
 formrow(s,425,'插件类型','DSH / TypeScript');formrow(s,490,'兼容基线','固定 rc.3');formrow(s,555,'能力检查','依赖就绪后可用' if compatible else '缺少必要接口')
 s.text(375,687,requirement,14,s.mute);s.text(375,726,'安装统一在商城进行，仍需开启并验证兼容环境。',13,s.mute)
 s.text(375,846,'返回时保留进入前的环境状态。',12,s.mute);s.btn(1146,824,177,'返回上一页');s.save()
