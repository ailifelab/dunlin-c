from pathlib import Path
from html import escape
import json
D=Path(__file__).resolve().parent
S=D/'svg'; S.mkdir(exist_ok=True)
PAGES=[]
class SVG:
 def __init__(self,slug,title,subtitle,group='界面',dark=False):
  self.slug,self.title,self.subtitle,self.group=slug,title,subtitle,group
  self.dark=dark; self.bg='#101113' if dark else '#FFFFFF'; self.ink='#F4F5F7' if dark else '#202124'; self.mute='#9EA4AE' if dark else '#727780'; self.panel='#1B1D21' if dark else '#F5F6F8'; self.line='#30343C' if dark else '#E3E6EB'; self.a=[]
  self.a.append(f'<svg xmlns="http://www.w3.org/2000/svg" xmlns:xlink="http://www.w3.org/1999/xlink" width="1440" height="1000" viewBox="0 0 1440 1000" role="img" aria-labelledby="title desc"><title id="title">{escape(title)}</title><desc id="desc">{escape(subtitle)}。Dunlin C macOS 待确认设计稿，全部示例数据为虚构。</desc><defs><marker id="arrow" markerWidth="8" markerHeight="8" refX="7" refY="4" orient="auto"><path d="M0 0 L8 4 L0 8" fill="#74859C"/></marker></defs>')
  self.rect(0,0,1440,1000,'#EAEDF1'); self.text(40,39,'DUNLIN C / macOS',15,'#5E665F',600); self.text(40,73,title,25,'#222923',600); self.text(1400,42,'DESIGN REVIEW  ·  2026.11.07  ·  V3',12,'#747B74',anchor='end'); self.text(40,966,subtitle,13,'#666E67'); self.text(1400,966,slug,12,'#666E67',anchor='end')
 def rect(self,x,y,w,h,fill=None,r=0,stroke=None,sw=1,dash=None):
  self.a.append(f'<rect x="{x}" y="{y}" width="{w}" height="{h}" rx="{r}" fill="{fill or self.bg}"'+(f' stroke="{stroke}" stroke-width="{sw}"' if stroke else '')+(f' stroke-dasharray="{dash}"' if dash else '')+'/>')
 def text(self,x,y,t,size=16,color=None,weight=400,anchor='start',mono=False):
  font='SFMono-Regular, Menlo, monospace' if mono else '-apple-system, BlinkMacSystemFont, PingFang SC, Helvetica Neue, Arial, sans-serif'
  self.a.append(f'<text x="{x}" y="{y}" font-family="{font}" font-size="{size}" font-weight="{weight}" text-anchor="{anchor}" fill="{color or self.ink}">{escape(str(t))}</text>')
 def lines(self,x,y,ls,size=16,color=None,step=29,weight=400):
  for i,t in enumerate(ls): self.text(x,y+i*step,t,size,color,weight)
 def line_(self,x1,y1,x2,y2,color=None,dash=None,arrow=False):
  self.a.append(f'<path d="M{x1} {y1} L{x2} {y2}" fill="none" stroke="{color or self.line}" stroke-width="1.5"'+(f' stroke-dasharray="{dash}"' if dash else '')+(' marker-end="url(#arrow)"' if arrow else '')+'/>')
 def route(self,points,dash=False):
  self.a.append('<path d="'+ ' '.join(('M' if i==0 else 'L')+str(x)+' '+str(y) for i,(x,y) in enumerate(points))+'" fill="none" stroke="#74859C" stroke-width="1.6"'+(' stroke-dasharray="6 5"' if dash else '')+' marker-end="url(#arrow)"/>')
 def circle(self,x,y,r,fill): self.a.append(f'<circle cx="{x}" cy="{y}" r="{r}" fill="{fill}"/>')
 def link(self,slug,draw):
  self.a.append(f'<a href="{slug}.svg" xlink:href="{slug}.svg">'); draw(); self.a.append('</a>')
 def icon(self,x,y,kind='chat',color=None):
  c=color or self.mute
  paths={'phone':'M2 12q8-9 16 0l-3 4-4-3v-3H9v3l-4 3z','speaker':'M2 7h4l5-4v14l-5-4H2zM14 6q5 4 0 8M16 3q8 7 0 14','chat':'M2 2h16v12H7l-5 4z','folder':'M1 5h7l3 3h9v11H1z','search':'M14 14l6 6M16 9a7 7 0 1 1-14 0a7 7 0 1 1 14 0','plus':'M10 2v16M2 10h16','gear':'M10 2v3M10 15v3M2 10h3M15 10h3M4 4l2 2M14 14l2 2M4 16l2-2M14 6l2-2M14 10a4 4 0 1 1-8 0a4 4 0 1 1 8 0','archive':'M2 2h16v4H2zM4 6v12h12V6M8 10h4','file':'M4 1h8l5 5v13H4zM12 1v6h5M7 11h7M7 14h7','chev':'M6 4l6 6-6 6','dots':'M3 10h1M9 10h1M15 10h1','panel':'M2 2h16v16H2zM8 2v16','check':'M3 10l4 4L17 4','mic':'M7 4a3 3 0 0 1 6 0v6a3 3 0 0 1-6 0zM4 9v2a6 6 0 0 0 12 0V9M10 17v3M6 20h8','video':'M1 4h12v12H1zM13 8l6-4v12l-6-4'}
  self.a.append(f'<path d="{paths.get(kind,paths["chat"])}" transform="translate({x} {y})" fill="none" stroke="{c}" stroke-width="1.5" stroke-linejoin="round" stroke-linecap="round"/>')
 def btn(self,x,y,w,label,primary=False,href=None):
  def draw():
   self.rect(x,y,w,38,self.ink if primary else self.bg,9,self.ink if primary else self.line); self.text(x+w/2,y+24,label,14,self.bg if primary else self.ink,500,anchor='middle')
  if href:self.link(href,draw)
  else:draw()
 def pill(self,x,y,w,label,color='#EAF2FF',ink='#326AA8'):
  self.rect(x,y,w,26,color,13); self.text(x+w/2,y+18,label,12,ink,500,anchor='middle')
 def field(self,x,y,w,label,value,helper=None):
  self.text(x,y,label,13,self.mute,500); self.rect(x,y+13,w,42,self.bg,8,self.line); self.text(x+14,y+40,value,15)
  if helper:self.text(x,y+76,helper,12,self.mute)
 def toggle(self,x,y,on=True):
  self.rect(x,y,37,22,'#007AFF' if on else self.line,11); self.circle(x+(26 if on else 11),y+11,8,'#FFFFFF')
 def card(self,x,y,w,h,title,body=None):
  self.rect(x,y,w,h,self.bg,12,self.line); self.text(x+22,y+33,title,18,weight=600)
  if body:self.lines(x+22,y+64,body,14,self.mute,25)
 def save(self):
  self.a.append('</svg>'); (S/(self.slug+'.svg')).write_text('\n'.join(self.a)); entry=dict(id=self.slug,title=self.title,description=self.subtitle,group=self.group)
  if any(p['id']==self.slug for p in PAGES): PAGES[next(i for i,p in enumerate(PAGES) if p['id']==self.slug)]=entry
  else: PAGES.append(entry)
 def shell(self,selected='new',title='新聊天',project=False,empty=False):
  self.rect(40,98,1360,830,self.bg,14,self.line); self.rect(40,98,246,830,self.panel,14)
  self.rect(270,98,16,830,self.panel); self.line_(286,98,286,928)
  for i,c in enumerate(['#ED6A5E','#F4BF50','#61C454']): self.circle(65+i*20,122,6,c)
  self.icon(248,113,'panel'); self.text(65,178,'Dunlin C',22,weight=600)
  nav=[('new','新聊天','plus','11-new-chat'),('search','搜索聊天','search','19-search'),('projects','项目','folder','14-projects')]
  for i,(key,label,ic,href) in enumerate(nav):
   yy=203+i*43
   if key==selected:self.rect(54,yy,218,36,'#282E38' if self.dark else '#E5EAF2',7)
   self.link(href,lambda yy=yy,label=label,ic=ic:(self.icon(68,yy+8,ic),self.text(101,yy+24,label,14)))
  self.text(67,367,'置顶',12,self.mute,600)
  self.icon(69,390,'chat'); self.text(101,405,'Dunlin C 的产品方向',13)
  self.text(67,458,'项目',12,self.mute,600); self.icon(244,444,'plus')
  for i,l in enumerate(['Dunlin C','个人知识库']):
   yy=480+i*38
   if project and i==0:self.rect(54,yy-5,218,35,'#282E38' if self.dark else '#E5EAF2',7)
   self.link('15-project-home',lambda yy=yy,l=l:(self.icon(69,yy,'folder'),self.text(101,yy+15,l,13)))
  self.text(67,584,'最近聊天',12,self.mute,600)
  for i,l in enumerate(['梳理运行时的职责','为新项目写一段简介','本地模型配置说明']):self.text(70,618+i*35,l,13,self.mute)
  self.link('20-archive',lambda:(self.icon(69,817,'archive'),self.text(101,832,'已归档',13,self.mute)))
  self.line_(56,858,269,858)
  self.link('21-settings-general',lambda:(self.icon(69,881,'gear'),self.text(101,896,'设置',14)))
  self.text(257,896,'⌘ ,',12,self.mute,anchor='end')
  
  if empty:
   self.rect(55,345,216,460,self.panel);self.text(69,378,'项目与最近聊天将显示在这里',12,self.mute)
  
  if not empty:
   self.rect(54,436,220,365,self.panel)
   self.text(67,458,'项目',12,self.mute,600); self.icon(245,444,'plus')
   self.text(66,493,'⌄',15,self.mute); self.link('17-project-settings',lambda:self.icon(84,478,'folder'));self.link('15-project-home',lambda:self.text(113,493,'Dunlin C',13))
   for j,label in enumerate(['完善配置页面','梳理运行时职责','讨论模型接入']):
    yy=521+j*35
    if project and j==0:self.rect(76,yy-17,193,30,'#282E38' if self.dark else '#E5EAF2',6)
    self.link('18-project-chat',lambda yy=yy,label=label:self.text(92,yy+3,label,12))
    self.link('31-organize',lambda yy=yy:self.text(254,yy+3,'⋯',15,self.mute,anchor='end'))
   self.text(66,642,'›',18,self.mute);self.icon(84,626,'folder');self.text(113,642,'个人知识库',13)
   self.text(67,698,'最近聊天',12,self.mute,600)
   self.text(70,734,'为新项目写一段简介',13,self.mute);self.text(70,770,'本地模型配置说明',13,self.mute)

  self.text(318,139,title,16,weight=600); self.link('50-identities',lambda:self.text(1120,139,'● 陈舟 ▾',13,self.mute)); self.link('58-permissions',lambda:self.text(1241,139,'授权 2',13,self.mute)); self.icon(1349,121,'dots'); self.line_(286,162,1400,162)
 def composer(self,x=440,y=754,w=800,active=False,project=False,placeholder='输入消息…',disabled=False):
  self.rect(x,y,w,126,self.bg,8,self.line)
  for dx,label,href in [(16,'附件','32-context'),(64,'截图',None),(123,'Skills 3','54-chat-skills'),(209,'权限 2','58-permissions')]:
   if href:self.link(href,lambda dx=dx,label=label:self.text(x+dx,y+23,label,12,self.mute))
   else:self.text(x+dx,y+23,label,12,self.mute)
  self.line_(x+108,y+9,x+108,y+28)
  if project:self.link('62-collaboration',lambda:self.text(x+287,y+23,'协作',12,self.mute))
  self.link('60-audio-call',lambda:self.icon(x+w-95,y+9,'mic'))
  self.link('61-video-call',lambda:self.icon(x+w-49,y+9,'video'))
  self.line_(x+12,y+34,x+w-12,y+34)
  self.text(x+16,y+63,placeholder,15,self.mute)
  self.link('13-model-switch',lambda:self.text(x+16,y+108,'本地 Qwen  ▾',12,self.mute))
  self.text(x+150,y+108,'Shift + Enter 换行',11,self.mute)
  self.rect(x+w-94,y+83,78,29,self.line if disabled else '#007AFF',6)
  self.text(x+w-55,y+103,'停止' if active else '发送',13,'#FFFFFF',500,anchor='middle')
 def settings(self,active,title,desc):
  self.rect(40,98,1360,830,self.bg,14,self.line); self.rect(40,98,260,830,self.panel,14); self.rect(284,98,16,830,self.panel); self.line_(300,98,300,928)
  for i,c in enumerate(['#ED6A5E','#F4BF50','#61C454']):self.circle(65+i*20,122,6,c)
  self.text(70,185,'设置',25,weight=600)
  items=[('general','通用','21-settings-general'),('identity','身份与家庭','50-identities'),('providers','服务商','22-providers'),('models','模型','24-models'),('import','导入配置','25-config-import'),('skills','Skills','51-global-skills'),('extensions','插件','27-extensions'),('store','商店与来源','55-marketplace'),('theme','外观与皮肤','45-themes'),('permissions','授权记录','58-permissions'),('privacy','权限与数据','26-privacy'),('media','语音与视频','46-media-settings'),('memory','记忆与知识库','49-memory-controls')]
  for i,(key,label,href) in enumerate(items):
   yy=216+i*44
   if key==active:self.rect(56,yy,228,37,'#E5EAF2',8)
   self.link(href,lambda yy=yy,label=label:self.text(78,yy+25,label,15))
  self.link('11-new-chat',lambda:self.text(73,879,'‹  返回 Dunlin C',14,self.mute))
  self.text(355,169,title,27,weight=600); self.text(355,202,desc,14,self.mute); self.line_(355,229,1343,229)
 def modal(self,title,subtitle,w=630,h=480):
  self.rect(40,98,1360,830,'#000000',14); self.a[-1]=self.a[-1].replace('/>',' opacity="0.16"/>'); x=(1440-w)/2;y=180
  self.rect(x,y,w,h,self.bg,16,self.line); self.text(x+30,y+44,title,23,weight=600); self.text(x+30,y+76,subtitle,14,self.mute); return x,y

exec(compile((D/'v4_style.py').read_text(), str(D/'v4_style.py'), 'exec'))

# 00 - architecture
s=SVG('00-architecture','软件架构 / 让界面与核心各司其职','实线 = 首版；虚线 = 后续。当前 C API 保持兼容，新增接口单独版本化。','架构')
s.rect(40,98,1360,830,'#FAFBFD',14)
s.pill(78,127,186,'V1 · macOS 14+ / arm64');s.text(1318,145,'进程 A · Dunlin C.app',14,'#5F7187',anchor='end')
for x,w,t,ls in [(78,390,'SwiftUI 呈现',['NavigationSplitView / List / Inspector','聊天 · 项目 · 设置 · 搜索 · 对话框','AppKit：NSTextView / NSOpenPanel']), (492,390,'应用服务 / Domain',['@MainActor + Observation · ViewModel','ChatCoordinator / ProjectRepository','ProfileRepository / PermissionCoordinator']), (906,412,'本地数据',['SQLite：标题 / 项目 / 草稿 / 搜索投影','Snapshots：C 管理 / UI 只读投影','Keychain：模型凭据（新增适配）'])]:s.card(x,175,w,153,t,ls)
s.route([(468,251),(490,251)]);s.route([(882,251),(904,251)]);s.route([(688,328),(688,382)])
s.card(78,382,1240,126,'RuntimeBridge / C ABI 适配层',['独立串行工作队列：RunRegistry → 配置快照 → C Runtime API → 回调复制 → AsyncStream → UI','取消用原子标记；审批只阻塞 worker；关闭先取消并排空；新增 ProviderSecretResolver 接缝接 Keychain'])
s.route([(688,508),(688,543)])
s.card(78,543,810,153,'Dunlin C · 复用当前库',['kernel：Scope / Service / Event     runtime：profile / config / session','plugins：Loop / 模型协议 / tool.pipeline     platform：HTTP / 文件 / 时钟','Dunlin C Runtime + Kernel + json-c + libcurl；GUI 不依赖 CLI / libedit'])
s.card(914,543,404,153,'模型服务',['OpenAI-compatible / Responses','Anthropic / Ollama / Gemini','协议实现 ≠ 每个真实服务已验证'])
s.route([(888,613),(912,613)])
s.rect(78,733,1240,146,'#F0F4FA',12,'#8A9EBB',1,'7 5');s.text(101,767,'后续进程 B · Node Plugin Host',21,weight=600);s.lines(101,799,['固定 DSH rc.3 + 原版 vendor/Cordis → 兼容适配器 → 逐包认证','C Tool Adapter ↔ 限长 JSON-RPC / stdio ↔ Node Host；不复刻第二套 Agent Loop'],15,'#53677E',27)
s.route([(350,696),(350,729)],True);s.text(640,724,'tools / config / event DTO；不传 C 指针或主服务商密钥',12,'#63758B')
s.save()

s=SVG('01-use-cases','软件用例 / 第一版与扩展边界','使用者、模型服务、本地文件与未来插件作者；不是页面跳转图。','架构');s.rect(40,98,1360,830,'#FAFBFD',14)
s.rect(290,152,855,699,'#FFFFFF',16,'#DDE4DA');s.text(316,187,'Dunlin C macOS · V1',20,weight=600)
def actor(x,y,label):
 s.circle(x,y,14,'#EDF2E9');s.a.append(f'<circle cx="{x}" cy="{y}" r="13" fill="none" stroke="#65765E" stroke-width="2"/>');s.line_(x,y+14,x,y+53,'#65765E');s.line_(x-25,y+29,x+25,y+29,'#65765E');s.line_(x,y+53,x-22,y+80,'#65765E');s.line_(x,y+53,x+22,y+80,'#65765E');s.text(x,y+108,label,15,anchor='middle')
actor(155,354,'使用者');actor(1272,304,'模型服务');actor(1272,550,'本地文件');actor(155,705,'插件作者 · 后续')
def uc(x,y,t,sub=None,dash=False):
 s.a.append(f'<ellipse cx="{x}" cy="{y}" rx="160" ry="43" fill="'+('#F1F5EF' if dash else '#F8F9F6')+'" stroke="#CAD3C6"'+(' stroke-dasharray="6 5"' if dash else '')+'/>');s.text(x,y-3 if sub else y+5,t,16,anchor='middle');
 if sub:s.text(x,y+19,sub,12,s.mute,anchor='middle')
for y,t,sub in [(262,'普通聊天','发送 / 流式回答 / 停止 / 续聊'),(391,'管理聊天','搜索 / 置顶 / 重命名 / 归档 / 导出'),(520,'管理项目','目录 / 指令 / 项目聊天 / 上下文'),(649,'配置模型','服务商 → 模型 → 默认与测试')]:
 uc(522,y,t,sub);s.line_(180,405,359,y,'#B7C0B2')
for y,t,sub in [(262,'请求与返回','文本 / 单 PNG / 错误状态'),(455,'读取明确选择的文件','范围校验 / 预览 / 本轮上下文'),(649,'管理设置与本地数据','外观 / 凭据 / 存储 / 恢复')]:uc(932,y,t,sub)
s.line_(682,262,772,262,'#B7C0B2');s.line_(1092,262,1245,350,'#B7C0B2');s.route([(772,455),(682,520)],True);s.text(721,473,'«extend»',11,s.mute,anchor='middle');s.line_(1092,455,1245,590,'#B7C0B2');s.line_(682,649,772,649,'#B7C0B2')
uc(522,785,'接入 Node / DSH 插件','注册工具 / 配置 / 生命周期',True);s.line_(184,753,360,785,'#9DAC93','6 5');s.text(790,779,'后续独立验收',15,'#6D7E64');s.text(790,803,'首版不承诺全生态兼容',13,s.mute);s.save()

s=SVG('02-run-lifecycle','运行与数据流 / 保存后才能成为历史','UI 临时文本、C 已提交历史、应用索引各有归属；AH_UNKNOWN 不自动重放。','架构');s.rect(40,98,1360,830,'#FAFBFD',14)
xs=[175,495,824,1200]
for x,l in zip(xs,['SwiftUI / MainActor','Coordinator / Worker','Dunlin C / Loop','存储 / 模型服务']):
 s.rect(x-111,137,222,48,'#EDF1E9',9);s.text(x,167,l,15,weight=600,anchor='middle');s.line_(x,196,x,679,'#D4DDD0','5 5')
steps=[(0,1,231,'发送 → 分配 runID / 冻结 profile'),(1,2,287,'串行进入 C Runtime API'),(2,3,343,'先写检查点 / 再发模型请求'),(3,2,399,'响应分片 / usage / 错误'),(2,1,455,'复制 callback 字节 → DTO'),(1,0,511,'节流展示 delta（仅临时）'),(2,3,567,'提交原子快照 / 返回终态'),(1,2,623,'空闲后读取 session_events'),(1,0,679,'按提交结果校准 UI / 更新搜索索引')]
for a,b,y,t in steps:s.route([(xs[a],y),(xs[b],y)]);s.text((xs[a]+xs[b])/2,y-10,t,12,'#4F6049',anchor='middle')
s.card(78,741,390,130,'正常状态',['idle → sending → streaming → completed','发送中 / 运行中 / 等待审批 / 正在停止'])
s.card(490,741,390,130,'可恢复状态',['cancelled / timeout / budget / failed','保留草稿；安全状态显式继续或新聊天'])
s.card(902,741,416,130,'结果未知 · 独立状态',['AH_UNKNOWN：可能已经发生外部效果','展示检查点；不自动重试或重复工具调用'])
s.save()

s=SVG('03-components','目录与组件 / macOS 独立维护','未来实现目录建议；这次仅创建 macos/design，未创建 Swift、C 或 Node 应用代码。','架构');s.rect(40,98,1360,830,'#FAFBFD',14)
s.card(78,142,555,710,'macos/（新增客户端边界）')
s.lines(108,221,['Dunlin C.xcodeproj       App / 签名 / 打包','Packages/','  DunlinUI/            SwiftUI 组件与主题','  DunlinDomain/        实体 / 用例 / ports','  DunlinRuntime/       Swift + C trampoline','  DunlinPersistence/   SQLite / Keychain','App/','  Scenes/              WindowGroup / Settings','  Features/Chat/       Transcript / Composer','  Features/Projects/   ProjectHome / Context','  Features/Settings/   Provider / Models','Resources/             本地化 / SF Symbols','Tests/                 单元 / 集成 / UI','BuildSupport/          C 构建与依赖锁','design/                本次 SVG 评审稿'],16,'#43546A',39)
s.card(663,142,655,256,'保持根目录职责',['公共 C 头文件 + kernel + runtime + plugins + platform','只通过公共 C ABI 接入；复用原 C 源码与测试','不复制核心、不解析终端输出、不把 UI 逻辑放入 CLI','新增密钥解析服务采用版本接口；旧 key_env 保留'])
s.card(663,422,655,203,'未来共享扩展目录 · extensions/node-host/',['package + 固定锁文件 + 兼容矩阵','host/：进程生命周期 / RPC / 限额 / 取消','adapters/dsh-rc3/：配置 / Tool / Service 子集','不承诺任意 npm 包或 DSH UI 插件直接运行'])
s.card(663,649,655,203,'页面 → 原生组件',['导航：NavigationSplitView + List(selection:)','聊天：ScrollView / LazyVStack + 原生 Markdown blocks','输入：NSTextView bridge；设置：Form / Table / Sheet','上下文：Inspector；选择文件：NSOpenPanel'])
s.save()

# welcome
s=SVG('10-onboarding','01 / 首次启动','首次配置走服务商 → 模型 → 开始聊天；可先浏览项目，发送前必须有可用模型。');s.shell(empty=True)
s.text(842,284,'Dunlin C',44,weight=600,anchor='middle');s.text(842,332,'让想法在你的 Mac 上继续。',22,s.mute,anchor='middle')
for x,n,t,ls in [(416,'01','连接模型',['使用自己的 API 服务','或连接本地模型']), (705,'02','准备一个项目',['关联本地文件夹','让相关聊天放在一起']), (994,'03','从一次对话开始',['保留聊天与项目上下文','随时回来继续'])]:
 s.card(x,398,250,188,t,ls);s.pill(x+20,533,44,n)
s.btn(687,634,310,'配置第一个服务商',True,'23-provider-edit');s.btn(752,687,180,'先浏览项目',False,'14-projects');s.text(842,795,'模型请求发往你配置的服务商；聊天保存在本机。',13,s.mute,anchor='middle');s.save()

s=SVG('11-new-chat','02 / 新聊天','Codex 式侧栏、留白与底部输入区；普通聊天默认零工具，输入内容由 C 核心处理。');s.shell()
s.text(842,360,'今天想一起做什么？',32,weight=600,anchor='middle');s.text(842,400,'从一个问题开始，或者打开你的项目。',16,s.mute,anchor='middle')
for x,t,ls in [(438,'把想法讲清楚',['梳理思路，写一份清楚的说明']), (850,'理解一段内容',['添加文本或一张 PNG 图片'])]:s.card(x,453,392,109,t,ls)
s.composer(y=621);s.pill(744,822,195,'本地 Qwen · 已设为默认');s.save()

s=SVG('12-chat','03 / 普通聊天 · 流式回答','停止按钮先进入“正在停止”；正文、公开推理和代码块分开呈现。');s.shell(selected='chat',title='为新项目写一段简介')
s.rect(720,215,518,72,s.panel,14);s.text(743,247,'帮我写一段 Dunlin C 的产品简介，简洁一些。',16);s.text(743,271,'强调它能连接自己的模型，并按项目整理聊天。',14,s.mute)
s.rect(439,339,29,29,s.ink,8);s.text(453,360,'D',17,s.bg,600,anchor='middle');s.text(481,360,'Dunlin C',15,weight=600);s.text(1124,360,'本地 Qwen',12,s.mute)
s.text(480,411,'⌄  公开推理摘要',13,s.mute);s.lines(480,453,['Dunlin C 是你的原生 Mac AI 工作空间。','连接云端或本地模型，把问题、想法与资料放进同一个项目，','在持续的对话中，让工作一步步成形。'],18,step=37)
s.rect(480,570,747,80,s.panel,10);s.text(501,602,'一句话版本',12,s.mute);s.text(501,632,'自己的模型，有条理的对话。',17);s.text(481,699,'●  正在生成…',13,'#3475B9');s.composer(active=True);s.save()

s=SVG('13-model-switch','04 / 换模型 · 保留原聊天','有历史时选择另一个模型会开启关联新聊天；不复制厂商私有状态，也不隐式清空当前历史。');s.shell(selected='chat',title='为新项目写一段简介');s.composer()
x,y=s.modal('使用另一个模型','这段聊天将继续保留在「本地 Qwen」下。',670,490)
s.rect(x+29,y+106,612,45,s.panel,8);s.icon(x+42,y+118,'search');s.text(x+73,y+135,'搜索已配置的模型',14,s.mute)
for i,(name,detail) in enumerate([('本地 Qwen','当前聊天 · 本地服务'),('DeepSeek · 自定义','DeepSeek 服务商 · 已测试'),('远程助手','OpenAI-compatible · 尚未测试')]):
 yy=y+180+i*60;s.text(x+32,yy,name,16,weight=500);s.text(x+32,yy+22,detail,12,s.mute);s.line_(x+30,yy+36,x+640,yy+36)
s.text(x+30,y+380,'新聊天从空历史开始，可以手动添加需要的上下文。',13,s.mute);s.btn(x+317,y+417,100,'取消',False,'12-chat');s.btn(x+431,y+417,210,'用此模型开启新聊天',True,'11-new-chat');s.save()

s=SVG('14-projects','05 / 项目列表','项目是目录、指令和相关聊天的组织单位；无需 Git，不自动扫描或上传整个文件夹。');s.shell(selected='projects',title='项目');s.text(335,238,'你的项目',29,weight=600);s.btn(1217,206,133,'＋ 新建项目',True,'16-project-create')
s.rect(335,271,1015,43,s.panel,9);s.icon(350,282,'search');s.text(383,298,'搜索项目名称或路径',14,s.mute)
for x,y,t,path,meta in [(335,346,'Dunlin C','~/workspace/ailifelab/dunlin-c','8 段聊天  ·  2 个固定上下文'),(856,346,'个人知识库','~/Documents/Knowledge','3 段聊天  ·  最近使用：昨天')]:
 s.link('15-project-home',lambda x=x,y=y,t=t,path=path,meta=meta:(s.card(x,y,493,223,t),s.icon(x+22,y+60,'folder'),s.text(x+53,y+76,path,14,s.mute),s.line_(x+22,y+119,x+471,y+119),s.text(x+22,y+155,meta,13,s.mute),s.text(x+22,y+192,'打开项目  →',14,'#386DB5')))
s.rect(335,601,1014,166,s.panel,12);s.text(365,642,'新项目，从一个文件夹开始。',20,weight=600);s.lines(365,676,['项目指令会用于后续请求；文件内容仅在你选择或允许读取时发送。','移除项目只移除应用里的关联，不删除磁盘上的文件夹。'],14,s.mute,27);s.save()

s=SVG('15-project-home','06 / 项目主页','项目内管理聊天与明确加入的上下文；指令、默认模型和目录在项目设置中维护。');s.shell(selected='projects',title='Dunlin C',project=True)
s.text(335,229,'Dunlin C',30,weight=600);s.text(335,264,'~/workspace/ailifelab/dunlin-c',14,s.mute);s.btn(1068,207,133,'项目设置',False,'17-project-settings');s.btn(1215,207,134,'新聊天',True,'18-project-chat')
s.pill(335,290,100,'目录可访问');s.pill(448,290,105,'可编辑 · 可执行');s.text(335,365,'聊天',17,weight=600);s.link('38-project-context',lambda:s.text(421,365,'上下文  2',16,s.mute));s.line_(335,382,1350,382)
for i,(t,sub,date) in enumerate([('梳理运行时的职责','本地 Qwen · 已完成','刚刚'),('设计模型配置流程','本地 Qwen · 已完成','今天'),('整理待验证的接口','远程助手 · 已停止','昨天'),('解释会话恢复机制','本地 Qwen · 已完成','11 月 5 日')]):
 yy=408+i*92;s.icon(350,yy+11,'chat');s.link('18-project-chat',lambda yy=yy,t=t:s.text(389,yy+26,t,16,weight=500));s.text(389,yy+52,sub,13,s.mute);s.text(1320,yy+28,date,13,s.mute,anchor='end');s.line_(335,yy+75,1350,yy+75)
s.text(335,840,'项目指令已启用 · 下一次请求使用最新保存的版本',13,s.mute);s.save()

s=SVG('16-project-create','07 / 新建项目','原生文件选择器返回目录；校验重名、目录可访问性，以及工作区与配置/会话目录的分离。');s.shell(selected='projects',title='项目')
x,y=s.modal('新建项目','将相关聊天和资料放在一起。',680,632);s.field(x+30,y+119,620,'项目名称','Dunlin C');s.field(x+30,y+209,460,'本地文件夹','尚未选择');s.btn(x+504,y+222,145,'选择文件夹…')
s.field(x+30,y+299,620,'默认模型','跟随全局默认  ▾');s.text(x+30,y+391,'项目指令（可选）',13,s.mute);s.rect(x+30,y+407,620,82,s.panel,8,s.line);s.text(x+45,y+437,'例如：先解释设计，再提出修改建议。',15,s.mute);s.text(x+30,y+523,'只建立关联；不会复制、上传或修改文件夹内容。',13,s.mute);s.btn(x+405,y+561,100,'取消',False,'14-projects');s.btn(x+519,y+561,131,'创建项目',True,'15-project-home');s.save()

s=SVG('17-project-settings','08 / 项目设置','目录变化只影响新聊天；已有聊天保留原工作区。指令版本在下一次请求前冻结。');s.shell(selected='projects',title='Dunlin C / 项目设置',project=True)
s.text(351,223,'项目设置',27,weight=600);s.field(351,267,960,'项目名称','Dunlin C');s.field(351,355,775,'默认文件夹','~/workspace/ailifelab/dunlin-c');s.btn(1146,368,165,'重新选择…');s.text(351,427,'更换目录后创建新的项目聊天；现有聊天保持原目录。',12,s.mute)
s.field(351,470,454,'默认模型','跟随全局默认 · 本地 Qwen  ▾');s.field(837,470,474,'文件访问','编辑与命令 · 按策略审批  ▾');s.text(351,569,'项目指令',13,s.mute);s.rect(351,582,960,115,s.panel,9,s.line);s.lines(369,611,['这是 Dunlin C 的 C11 运行时项目。','保持 kernel / plugin / platform / CLI 的职责边界。','在提出方案前，先说明现有接口及需要新增的部分。'],15,step=30)
s.text(351,732,'保存后用于下一次请求；运行中的请求保持自己的配置快照。',13,s.mute);s.btn(1170,765,141,'保存更改',True,'15-project-home');s.line_(351,834,1311,834);s.text(351,876,'移除项目关联…',14,'#A34E43');s.text(544,876,'本地文件不受影响；关联聊天可转为普通分组或一并归档。',13,s.mute);s.save()

s=SVG('18-project-chat','09 / 项目聊天 · 上下文侧栏','右侧是本轮明确使用的资料与项目指令；首版不展示终端、自动修改文件或 Git 工作树。');s.shell(selected='chat',title='Dunlin C / 梳理运行时的职责',project=True);s.line_(1076,162,1076,928)
s.rect(568,210,458,82,s.panel,13);s.lines(588,242,['结合 runtime.md，解释 SwiftUI 应该','通过哪一层调用 C 核心。'],16,step=27)
s.text(337,355,'Dunlin C',16,weight=600);s.pill(337,380,225,'已读取 docs/runtime.md');s.lines(337,450,['建议增加一个独立的 RuntimeBridge。','界面只处理用户操作与显示状态，','阻塞的 C 回合由专用串行工作线程执行。'],17,step=34)
s.rect(337,576,688,76,s.panel,9);s.text(356,605,'SwiftUI → Coordinator → C ABI → Dunlin C',15,mono=True);s.text(356,631,'事件返回前复制数据，再更新主线程界面。',14,s.mute)
s.composer(x=337,y=752,w=688,project=True)
s.text(1100,199,'上下文',16,weight=600);s.text(1100,237,'本轮资料',12,s.mute);s.icon(1100,258,'file');s.text(1128,273,'runtime.md',14);s.text(1128,297,'已加入 · 文本',12,s.mute);s.icon(1100,331,'file');s.text(1128,346,'AGENTS.md',14);s.text(1128,370,'已加入 · 项目指令参考',12,s.mute);s.btn(1100,409,272,'＋ 添加文件','', '32-context');s.line_(1100,477,1373,477);s.text(1100,511,'项目指令',14,weight=600);s.lines(1100,547,['保持 C 核心职责边界。','先说明现状，再提出方案。'],13,s.mute,25);s.text(1100,639,'模型',12,s.mute);s.text(1100,668,'本地 Qwen',15);s.text(1100,707,'文件访问 · 只读',13,s.mute);s.save()

s=SVG('19-search','10 / 搜索聊天','搜索标题与已提交的可见消息索引；可按项目与归档状态筛选，结果可定位消息。');s.shell(selected='search',title='搜索聊天');s.rect(352,221,978,56,s.panel,11);s.icon(369,239,'search');s.text(406,255,'运行时',19);s.pill(352,299,103,'全部项目 ▾');s.pill(467,299,95,'未归档 ▾');s.text(352,371,'3 条结果',13,s.mute)
for i,(t,project,match) in enumerate([('梳理运行时的职责','Dunlin C · 今天','…阻塞的 C 回合由专用串行工作线程执行…'),('解释会话恢复机制','Dunlin C · 11 月 5 日','…运行时使用已提交的快照恢复，不重放未知结果…'),('本地模型配置说明','普通聊天 · 11 月 4 日','…模型配置在下一次运行时打开时应用…')]):
 yy=395+i*139;s.rect(352,yy,978,118,s.bg,11,s.line);s.link('18-project-chat',lambda yy=yy,t=t:s.text(375,yy+34,t,18,weight=500));s.text(375,yy+62,project,12,s.mute);s.text(375,yy+91,match,14,s.mute)
s.text(352,868,'⌘ K 搜索  ·  ↑ ↓ 选择  ·  Enter 打开  ·  Esc 返回',12,s.mute);s.save()

s=SVG('20-archive','11 / 已归档','归档只改变显示元数据；恢复聊天不复制或重写 C 历史。永久删除走独立确认。');s.shell(title='已归档');s.text(351,230,'已归档的聊天',28,weight=600);s.text(351,268,'需要时，可以随时移回最近聊天。',15,s.mute)
for i,(t,sub) in enumerate([('最初的产品命名','普通聊天 · 11 月 2 日'),('旧版本接口清单','Dunlin C · 11 月 1 日'),('模型接入草稿','普通聊天 · 10 月 30 日')]):
 yy=318+i*122;s.card(351,yy,980,100,t,[sub]);s.btn(1080,yy+30,90,'恢复');s.btn(1185,yy+30,120,'永久删除…',False,'31-organize')
s.text(351,781,'永久删除会移除该聊天的本地历史与索引；归档不会。',13,s.mute);s.save()

s=SVG('21-settings-general','12 / 设置 · 通用','基础设置即时持久保存；行为设置影响下一次操作，模型请求设置在下一回合生效。');s.settings('general','通用','熟悉的原生设置，只保留首版必要选项。')
rows=[('外观','系统  ▾','跟随 macOS 的浅色与深色外观'),('语言','简体中文  ▾','首版中文；文案预留本地化'),('发送消息','Enter 发送  ▾','Shift + Enter 始终换行'),('字号','标准  ▾','同时调整聊天正文和代码块'),('显示公开推理摘要','toggle','仅展示模型实际返回的公开内容'),('完成时通知','toggle','仅在应用不在前台时提示')]
for i,(name,value,help_) in enumerate(rows):
 yy=267+i*94;s.text(355,yy,name,16,weight=500);s.text(355,yy+27,help_,13,s.mute)
 if value=='toggle':s.toggle(1276,yy-14)
 else:s.btn(1120,yy-22,193,value)
 s.line_(355,yy+55,1343,yy+55)
s.text(355,883,'更改已保存',13,'#57754E');s.text(1343,883,'Dunlin C · 版本与诊断信息…',13,s.mute,anchor='end');s.save()

s=SVG('22-providers','13 / 设置 · 服务商','按 DSH 的服务商路由组织模型；连接测试与保存、应用是不同状态。');s.settings('providers','服务商','一个服务商保存地址、协议和凭据；多个模型共用连接。');s.btn(1190,159,153,'＋ 添加服务商',True,'23-provider-edit')
for i,(name,route,api,status) in enumerate([('本地模型','local','Chat Completions','已测试'),('DeepSeek','deepseek-custom','Chat Completions','已测试'),('远程助手','remote','Responses','未测试')]):
 yy=267+i*161;s.card(355,yy,988,136,name);s.pill(508,yy+15,91,status,'#EAF2FF' if i<2 else '#F2EEE3','#326AA8' if i<2 else '#8F7848');s.text(377,yy+67,'路由  '+route+'     协议  '+api,14,s.mute);s.text(377,yy+101,'127.0.0.1:8000/v1' if i==0 else '自定义服务地址 · 凭据已保存到钥匙串',13,s.mute);s.btn(1197,yy+49,121,'编辑…',False,'23-provider-edit' if i==0 else '33-api-key')
s.text(355,818,'导入 DSH 配置可先查看字段映射与兼容性报告。',14,s.mute);s.btn(355,841,162,'导入配置…',False,'25-config-import');s.save()

s=SVG('23-provider-edit','14 / 服务商编辑','示例地址不代表真实服务推荐；测试只验证选定协议和模型，不代表全部模型兼容。');s.settings('providers','添加服务商','连接信息与模型参数分开管理。')
s.field(355,267,462,'显示名称','本地模型');s.field(849,267,494,'路由 ID','local');s.field(355,361,462,'协议','OpenAI-compatible / Chat Completions  ▾');s.field(849,361,494,'Base URL','http://127.0.0.1:8000/v1');s.field(355,454,988,'认证方式','无需认证（本地服务）  ▾');s.text(355,532,'使用 API Key 时，明文输入仅存入 macOS 钥匙串；配置保留引用。',13,s.mute)
s.rect(355,560,988,126,s.panel,12);s.text(378,593,'测试连接',17,weight=600);s.text(378,626,'测试模型 ID',13,s.mute);s.rect(486,605,422,42,s.bg,8,s.line);s.text(503,632,'qwen-local',15);s.btn(1135,605,183,'发送测试请求');s.text(355,723,'●  尚未测试',14,'#8F7848');s.text(355,753,'发送一条最小测试消息可能产生服务商费用。',12,s.mute);s.btn(1099,811,100,'取消',False,'22-providers');s.btn(1213,811,130,'保存',True,'22-providers');s.save()

s=SVG('24-models','15 / 设置 · 模型与参数','服务商 → 模型 → 默认选择；能力显式声明，未声明的推理强度或图片能力不开放。');s.settings('models','模型','按服务商组织可选模型，为聊天设置明确的默认项。')
s.rect(355,260,313,603,s.panel,12);s.text(377,295,'已配置模型',15,weight=600)
for i,(t,sub) in enumerate([('本地 Qwen','local / qwen-local'),('DeepSeek · 自定义','deepseek-custom / reasoner'),('远程助手','remote / assistant')]):
 yy=322+i*88
 if i==0:s.rect(367,yy,289,73,s.bg,9,s.line)
 s.text(383,yy+28,t,15,weight=500);s.text(383,yy+53,sub,11,s.mute)
s.btn(376,800,272,'＋ 添加模型');s.field(704,278,639,'模型显示名','本地 Qwen');s.field(704,368,304,'所属服务商','local  ▾');s.field(1040,368,303,'模型 ID','qwen-local');s.field(704,458,304,'推理能力','未声明  ▾');s.field(1040,458,303,'默认推理强度','服务商默认  ▾');s.text(704,550,'图片输入（PNG）',15);s.toggle(1295,533,False);s.text(704,582,'只有经验证支持图片的模型才可启用。',12,s.mute);s.link('34-model-advanced',lambda:s.text(704,782,'高级参数…',14,s.mute));s.text(704,630,'设为全局默认模型',15);s.toggle(1295,613,True);s.rect(704,670,639,76,'#F1F4F9',9);s.lines(723,699,['配置保存与切换模型是独立操作。','切换时保留同一聊天，检查目标模型的能力。'],13,'#657389',23);s.btn(1141,800,202,'保存模型',True);s.save()

s=SVG('25-config-import','16 / 配置导入 · DSH 子集','只接受静态数据；先预览再写入。动态标签、includes、插件代码与无法映射的字段明确拒绝。');s.settings('import','导入配置','从 DSH 的静态 JSON / YAML 配置生成 Dunlin C 配置草案。')
s.rect(355,263,988,88,s.panel,12);s.icon(378,292,'file');s.text(412,297,'dsh.config.yaml',17,weight=500);s.text(412,325,'静态解析完成 · 尚未写入',13,s.mute);s.btn(1173,285,145,'选择文件…')
s.text(355,398,'本次将导入',18,weight=600)
for i,(l,r) in enumerate([('2 个服务商','baseURL / api / 凭据引用 → 本地连接'),('3 个模型','models[] → 显式模型清单'),('默认模型','由你在导入后确认')]):
 yy=435+i*49;s.text(374,yy,l,15);s.text(642,yy,r,14,s.mute);s.line_(355,yy+19,1343,yy+19)
s.rect(355,605,988,123,'#F8F2E5',11);s.text(379,639,'需要处理的 2 项',16,'#8D7035',600);s.lines(379,672,['modelOverrides：仅有受锁定的内置目录快照时可展开；本次需改为显式 models。','!!js / include：不执行，请移除动态字段后重新导入。'],14,'#8D7035',27)
s.text(355,772,'凭据内容已遮罩；导入时明确选择密钥或重新填写，不继承未知环境变量。',13,s.mute);s.btn(1038,820,130,'取消',False,'22-providers');s.btn(1181,820,162,'修正后重新检查');s.save()

s=SVG('26-privacy','17 / 设置 · 权限与数据','项目文件读写、命令权限与个人记忆范围分别管理；删除聊天可同步清理专属缓存。');s.settings('privacy','权限与数据','每一份上下文都知道来自哪里。')
s.card(355,263,988,151,'文件访问',['普通聊天：只接收你主动添加的文本或 PNG。','项目聊天：支持编辑文件与执行命令；授权范围可以独立调整。','修改有差异记录；命令展示工作目录、参数、输出与退出码。'])
s.card(355,440,988,138,'本机存储',['聊天、项目与索引保存在此 Mac；发送时内容交给所选模型服务。','模型 API Key 保存在 macOS 钥匙串；诊断导出会遮罩凭据和正文。']);s.btn(1153,485,164,'在 Finder 中显示')
s.card(355,604,988,149,'数据管理',['导出聊天会生成 Markdown / JSON；导出不包含 API Key。','清除搜索索引后可从已提交历史重建；不会删除聊天。']);s.btn(1153,636,164,'重建搜索索引');s.btn(1153,683,164,'查看归档',False,'20-archive');s.text(355,810,'删除全部本机聊天…',14,'#A34E43');s.text(355,844,'需要二次确认；不会删除项目目录中的文件。',13,s.mute);s.save()

s=SVG('27-extensions','18 / 扩展预留 · 后续版本','这是未来扩展入口示意，V1 不显示可安装按钮；正式首版可隐藏整个入口。');s.settings('extensions','扩展','将来接入 DSH / Node 插件，延续同一套聊天和项目体验。');s.pill(355,264,144,'后续版本 · 不可用','#F2EEE3','#8F7848')
s.card(355,321,988,173,'第一阶段：工具类插件',['独立 Node 宿主启动固定版本插件，向 Dunlin C 注册工具与配置。','调用统一经过 C Loop 的校验、审批、pending 与结果提交。','在兼容清单中区分可运行、需要适配和暂不支持。'])
s.card(355,522,475,232,'后续支持范围',['工具 / 配置 / 界面贡献 / 主题','MCP / Skill adapter（分阶段）','每个插件有来源、版本与权限','故障只影响对应宿主实例'])
s.card(854,522,489,232,'仍需单独设计',['Cordis 服务与生命周期语义','可改写 hooks / inbox / HMR','DSH UI 插件与自定义渲染','不保证任意 npm 包直接运行'])
s.text(355,811,'Node 进程隔离用于故障与资源管理，不等于恶意代码安全沙箱。',13,s.mute);s.save()

s=SVG('28-chat-error','19 / 失败状态 · 可操作的错误','连接失败、认证失败、限流分开文案；重试需明确用户操作，不吞掉原输入。');s.shell(selected='chat',title='本地模型配置说明');s.rect(722,226,517,65,s.panel,12);s.text(743,264,'请解释一下如何选择模型协议。',17)
s.rect(440,352,798,186,'#FAF2EF',13,'#ECD9D2');s.text(463,391,'无法连接本地模型',20,'#984E3C',600);s.lines(463,428,['连接被拒绝。请确认服务已启动，且服务商地址正确。','你的消息仍保留；当前请求未收到回答。'],15,'#8A6255',29);s.btn(463,476,112,'重试');s.btn(589,476,149,'检查服务商',False,'22-providers');s.text(760,501,'查看脱敏详情 ▾',12,'#8A6255');s.composer(placeholder='补充你的问题…');s.save()

s=SVG('29-recovery','20 / 中断恢复 · 结果未知','用于未来工具运行或恢复到未知检查点时的保护状态；不把“继续”设计成盲目重发。');s.shell(selected='chat',title='恢复聊天');
x,y=s.modal('这次操作的结果尚未确认','上次运行在提交结果之前中断。',700,520);s.rect(x+30,y+108,640,167,'#F8F2E5',10);s.text(x+49,y+142,'为避免重复执行，暂时不能重试。',17,'#8D7035',600);s.lines(x+49,y+177,['最后一个已保存的步骤：请求已发出，结果未完整提交。','已提交的聊天仍然可读，临时生成内容可能没有保存。','如果涉及外部工具，需要先检查实际效果。'],14,'#8D7035',30);s.btn(x+30,y+306,231,'查看已保存的聊天');s.btn(x+275,y+306,203,'查看恢复详情');s.text(x+30,y+391,'新聊天不会自动重复上次操作，也不会清除原检查点。',13,s.mute);s.btn(x+340,y+445,140,'保留并关闭',False,'20-archive');s.btn(x+494,y+445,176,'开启新聊天',True,'11-new-chat');s.save()

s=SVG('30-dark-chat','21 / 深色外观','与浅色模式使用同一布局、层级与组件；避免仅依赖颜色表达状态。',dark=True);s.shell(selected='chat',title='Dunlin C 的产品方向');s.rect(719,225,518,72,s.panel,13);s.text(741,267,'第一版先把聊天和项目做好。',17);s.text(440,366,'Dunlin C',16,weight=600);s.lines(440,426,['可以。我们先建立一个清楚、稳定的工作空间：','普通聊天负责快速交流；项目把资料与长期讨论放在一起。','模型连接独立配置，后续插件接入同一个核心运行流程。'],18,step=38);s.rect(440,571,797,91,s.panel,10);s.text(462,607,'下一步',13,s.mute);s.text(462,637,'确认架构、页面结构与首版范围。',17);s.text(440,708,'复制   ·   导出   ·   开启关联新聊天',12,s.mute);s.composer();s.save()

s=SVG('31-organize','22 / 聊天整理 · 菜单与删除确认','重命名、置顶、归档、导出都是应用层能力；删除先停止运行并明确影响范围。');s.shell(selected='chat',title='最初的产品命名');s.rect(1118,155,248,235,s.bg,12,s.line)
for i,t in enumerate(['重命名…','置顶聊天','导出聊天…','归档','永久删除…']):s.text(1142,191+i*39,t,14,'#A34E43' if i==4 else s.ink)
x,y=s.modal('永久删除这段聊天？','「最初的产品命名」',650,395);s.lines(x+30,y+129,['这会删除本机保存的消息、附件副本和搜索索引。','不会删除原始文件或项目文件夹。','删除后无法在 Dunlin C 中恢复。'],15,s.mute,33);s.btn(x+286,y+320,130,'取消',False,'20-archive');s.btn(x+430,y+320,190,'永久删除');s.save()

s=SVG('32-context','23 / 资料与读取确认','只读文本文件显式加入；PNG 每轮一张且依赖模型能力。PDF、目录全量上传和任意附件后续。');s.shell(selected='chat',title='Dunlin C / 添加上下文',project=True)
x,y=s.modal('添加本轮上下文','这些内容将在下一条消息中发送给所选模型。',720,625)
s.rect(x+30,y+107,660,94,s.panel,10);s.icon(x+48,y+125,'file');s.text(x+81,y+141,'docs/runtime.md',16,weight=500);s.text(x+81,y+170,'项目内文本文件 · 预览后添加',13,s.mute)
s.text(x+30,y+240,'内容预览',13,s.mute);s.rect(x+30,y+255,660,173,s.panel,9,s.line);s.lines(x+48,y+286,['# Dunlin C · Runtime API','GUI 将运行实例放在工作线程。','在宿主回调中复制投递信息。','取消回调读取宿主维护的原子标记。'],14,step=31)
s.text(x+30,y+465,'超出模型/运行时长度限制时提示裁剪，不静默截断。',13,s.mute);s.text(x+30,y+494,'正文为本次读取快照；发送前可移除。',13,s.mute);s.btn(x+415,y+551,110,'取消',False,'18-project-chat');s.btn(x+539,y+551,150,'添加上下文',True,'18-project-chat');s.save()

s=SVG('33-api-key','24 / 凭据配置 · API Key','密钥只写入 Keychain；锁定、用户取消授权和连接失败分别处理，不把保存成功当作测试成功。');s.settings('providers','编辑服务商','远程助手 · 自定义连接')
s.field(355,267,462,'显示名称','远程助手');s.field(849,267,494,'路由 ID','remote');s.field(355,361,462,'协议','Responses  ▾');s.field(849,361,494,'Base URL','https://api.example.com/v1');s.field(355,455,988,'认证方式','API Key · macOS 钥匙串  ▾');s.field(355,549,802,'API Key','••••••••••••••••••••••••••••');s.btn(1173,562,170,'替换密钥…');s.text(355,625,'已保存 · 仅显示密钥状态，不回读展示完整密钥。',13,s.mute)
s.rect(355,659,988,86,'#F8F2E5',10);s.text(377,692,'钥匙串已锁定',16,'#8D7035',600);s.text(377,721,'解锁后才能测试或发送请求；聊天草稿保持不变。',14,'#8D7035');s.btn(1159,683,160,'重新授权');s.btn(1037,816,146,'测试连接');s.btn(1197,816,146,'保存',True,'22-providers');s.save()

s=SVG('34-model-advanced','25 / 模型参数 · 能力约束','参数按 C 协议与实际模型能力验证；DSH 的 catalog 上限、请求上限与 effort 枚举不混用。');s.settings('models','模型参数','本地 Qwen / qwen-local · 基础参数优先，协议细节逐步展开。')
s.field(355,278,462,'单次输出 token 上限','4096');s.field(849,278,494,'Temperature','服务商默认');s.text(355,353,'范围 1–65536；实际可用值取决于模型与服务商。',12,s.mute);s.field(355,406,462,'推理强度','服务商默认  ▾');s.field(849,406,494,'回合超时','120 秒');s.text(355,482,'这个模型尚未声明推理能力，将使用服务商默认设置。',12,s.mute)
s.card(355,525,988,112,'模型上下文窗口',['首版不做精确 token 预估；只使用已知的输入字节与运行时预算限制。','没有服务商 usage 时显示“未知”，不用字节数冒充 token 数。'])
s.rect(355,665,988,78,'#F1F4F9',10);s.text(378,696,'已保存 · 下一回合生效',16,'#326AA8',600);s.text(378,723,'当前运行继续使用已冻结的配置；应用失败时保留上个可用版本。',13,'#326AA8');s.btn(1040,817,140,'恢复默认');s.btn(1194,817,149,'保存参数',True,'24-models');s.save()

s=SVG('35-project-unavailable','26 / 项目目录不可用','路径不存在、外置磁盘离线和权限丢失保留项目与历史；重新选择时校验目录身份。');s.shell(selected='projects',title='个人知识库',project=True);s.text(350,236,'个人知识库',29,weight=600);s.text(350,272,'/Volumes/Archive/Knowledge',14,s.mute)
s.rect(350,318,984,168,'#F8F2E5',12);s.text(376,358,'找不到项目文件夹',21,'#8D7035',600);s.lines(376,394,['可能是磁盘未连接，或文件夹已经移动。','仍然可以阅读已保存的聊天，重新连接前不能读取新文件。'],15,'#8D7035',28);s.btn(1082,350,220,'重新选择文件夹…');s.btn(1082,403,220,'重试访问')
s.text(350,545,'已保存的聊天',18,weight=600);s.card(350,575,984,94,'知识库的分类方式',['本地 Qwen · 昨天']);s.card(350,687,984,94,'整理阅读记录',['本地 Qwen · 11 月 5 日']);s.text(350,845,'更换为另一个目录会用于新聊天，已有聊天保留原工作区。',13,s.mute);s.save()

s=SVG('36-running-states','27 / 运行状态 · 排队与停止','首版同一时刻运行一个回合；切换页面可保留草稿，不会开始第二个隐式并发回合。');s.shell(selected='chat',title='为新项目写一段简介');s.text(440,282,'等待当前回复完成',27,weight=600);s.lines(440,329,['「梳理运行时的职责」正在生成回复。','你可以继续编辑这段聊天的草稿。'],16,s.mute,30);s.btn(440,416,195,'返回正在运行的聊天',False,'18-project-chat');s.composer(placeholder='帮我写一段新项目的简介…',disabled=True);s.text(440,724,'回复完成后，请手动发送这段草稿。',13,s.mute);s.text(440,531,'停止过程',14,s.mute);s.rect(440,555,798,110,s.panel,12);s.text(463,590,'正在停止…',18,weight=600);s.text(463,624,'停止完成前请稍候；关闭窗口时，Dunlin C 会先结束当前请求。',14,s.mute);s.save()

s=SVG('37-empty-states','28 / 空状态与无搜索结果','空列表给出下一步；无匹配结果保留搜索条件，历史为空不意味着核心文件可删除。');s.shell(selected='search',title='搜索聊天');s.rect(352,222,978,55,s.panel,10);s.icon(371,239,'search');s.text(407,256,'尚未讨论过的主题',18);s.pill(352,299,111,'Dunlin C ▾');s.text(843,441,'没有找到相关聊天',25,weight=600,anchor='middle');s.text(843,480,'试试其他关键词，或移除项目筛选。',15,s.mute,anchor='middle');s.btn(758,523,170,'清除筛选');s.rect(352,643,978,166,s.panel,12);s.text(376,681,'新项目的空状态',17,weight=600);s.text(376,718,'这里还没有聊天。从一个问题开始，项目上下文会跟随新的对话。',15,s.mute);s.btn(1160,693,143,'开始聊天',True,'18-project-chat');s.save()


s=SVG('38-project-context','29 / 项目上下文 · 固定资料','固定上下文仅建立引用；使用前读取当前版本，变更时明确提示；可移除而不删除源文件。');s.shell(selected='projects',title='Dunlin C / 上下文',project=True)
s.text(350,226,'Dunlin C',29,weight=600);s.text(350,268,'项目上下文',17,weight=600);s.btn(1159,230,173,'＋ 添加项目文件',True,'32-context');s.line_(350,294,1333,294)
s.rect(350,322,983,95,s.panel,11);s.text(373,357,'新聊天会列出这些资料，发送前可以取消勾选。',17,weight=500);s.text(373,387,'只在本轮确认使用后读取和发送；不会后台持续上传。',14,s.mute)
for i,(name,state) in enumerate([('docs/runtime.md','已固定 · 当前版本可访问'),('AGENTS.md','文件已更新 · 下次使用前重新预览')]):
 yy=451+i*139;s.card(350,yy,983,113,name,[state]);s.btn(1044,yy+38,116,'预览',False,'32-context');s.btn(1174,yy+38,133,'移除引用')
s.text(350,785,'资料内容是参考信息，不会自动变成高优先级项目指令。',13,s.mute);s.link('15-project-home',lambda:s.text(350,854,'‹  返回项目聊天',14));s.save()

s=SVG('39-import-ready','30 / 配置导入 · 确认与应用','通过静态字段检查后，确认差异和凭据关联；默认导入为新路由，避免覆盖旧会话的模型身份。');s.settings('import','确认导入','dsh.config.yaml · 已通过静态检查，尚未保存或测试连接。')
s.pill(355,262,142,'静态检查通过');s.text(355,336,'原配置 → Dunlin C',18,weight=600)
for i,(a,b) in enumerate([('providers.local','新服务商：local-imported'),('openai-completions','协议：Chat Completions'),('models[0].id = qwen-local','新模型：本地 Qwen（导入）'),('apiKeyEnv = LOCAL_MODEL_KEY','不复制环境变量；稍后关联钥匙串')]):
 yy=381+i*55;s.text(376,yy,a,14);s.text(824,yy,b,14,s.mute);s.line_(355,yy+22,1343,yy+22)
s.rect(355,621,988,101,s.panel,11);s.text(378,657,'导入后仍需要完成连接设置',17,weight=600);s.text(378,691,'已有服务商与聊天保持原配置；新模型不会自动替换全局默认。',14,s.mute);s.btn(1035,797,140,'返回检查',False,'25-config-import');s.btn(1189,797,154,'确认导入',True,'22-providers');s.text(355,884,'成功后显示「已导入 · 未测试」；连接与模型测试通过后再设为默认。',12,s.mute);s.save()

exec(compile((D/'revision_pages.py').read_text(), str(D/'revision_pages.py'), 'exec'))
exec(compile((D/'v3_pages.py').read_text(), str(D/'v3_pages.py'), 'exec'))
exec(compile((D/'v4_pages.py').read_text(), str(D/'v4_pages.py'), 'exec'))
exec(compile((D/'v5_pages.py').read_text(), str(D/'v5_pages.py'), 'exec'))
PAGES.sort(key=lambda p:p['id'])
(D/'pages.json').write_text(json.dumps(PAGES,ensure_ascii=False,indent=2))
print(f'Generated {len(PAGES)} SVG files')
