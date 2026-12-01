# -*- coding: utf-8 -*-
# Static SVG material studies, not a native UI implementation.
def visible(t):
 return str(t).replace('望仔','设备端').replace('旺仔','设备端').replace('HomeView','设备项目').replace('homeview','设备项目')
old_init=SVG.__init__
def modern_init(self,*args,**kw):
 old_init(self,*args,**kw)
 self.a[0]=self.a[0].replace('</defs>', '''<linearGradient id="glassL" x1="0" y1="0" x2="1" y2="1"><stop stop-color="#FFFFFF" stop-opacity=".90"/><stop offset=".5" stop-color="#E4ECF8" stop-opacity=".84"/><stop offset="1" stop-color="#E8E3F2" stop-opacity=".91"/></linearGradient><linearGradient id="glassD" x1="0" y1="0" x2="1" y2="1"><stop stop-color="#3C4351" stop-opacity=".94"/><stop offset=".5" stop-color="#252C37" stop-opacity=".96"/><stop offset="1" stop-color="#302D3C" stop-opacity=".94"/></linearGradient><linearGradient id="toolbarL" x1="0" y1="0" x2="0" y2="1"><stop stop-color="#FFFFFF" stop-opacity=".96"/><stop offset="1" stop-color="#E4EAF2" stop-opacity=".89"/></linearGradient><linearGradient id="toolbarD" x1="0" y1="0" x2="0" y2="1"><stop stop-color="#4A5360" stop-opacity=".97"/><stop offset="1" stop-color="#2C323C" stop-opacity=".96"/></linearGradient></defs>''')
 self.a=[x.replace('2026.11.07  ·  V3','2026.11.07  ·  V5.1') for x in self.a]
def glass(self,x,y,w,h,r=16):
 self.rect(x,y,w,h,'url(#toolbarD)' if self.dark else 'url(#toolbarL)',r,'#59616E' if self.dark else '#FFFFFF')
def button(self,x,y,w,label,primary=False,href=None,disabled=False,destructive=False):
 def draw():
  fill=('#30343B' if self.dark else '#ECEEF1') if disabled else '#0069D6' if primary else ('#2A2E35' if self.dark else '#FFFFFF')
  ink=('#7B828B' if self.dark else '#9A9FA7') if disabled else '#FFFFFF' if primary else '#C83F3F' if destructive else self.ink
  self.rect(x,y,w,34,fill,9,None if primary or disabled else self.line);self.text(x+w/2,y+22,label,13,ink,500,anchor='middle')
 if href and not disabled:self.link(href,draw)
 else:draw()
def sidebar_material(self,right):
 # One continuous V4 gradient; no narrow overlay or vertical border stroke.
 fill='url(#glassD)' if self.dark else 'url(#glassL)'
 self.a.append(f'<path d="M62 98 H{right} V928 H62 A22 22 0 0 1 40 906 V120 A22 22 0 0 1 62 98 Z" fill="{fill}"/>')
def shell(self,selected='new',title='新聊天',project=False,empty=False):
 self.rect(40,98,1360,830,self.bg,22,self.line)
 sidebar_material(self,286)
 for i,c in enumerate(['#ED6A5E','#F4BF50','#61C454']):self.circle(65+i*20,122,6,c)
 self.glass(230,108,41,29,12);self.icon(240,113,'panel')
 self.text(67,179,'Dunlin C',20,weight=600)
 for i,(key,label,ic,href) in enumerate([('new','新聊天','plus','11-new-chat'),('search','搜索','search','19-search'),('projects','项目','folder','14-projects')]):
  yy=204+i*41
  if key==selected:self.rect(54,yy,218,34,'#53617A' if self.dark else '#CEDFF4',8)
  self.link(href,lambda yy=yy,label=label,ic=ic,key=key:(self.icon(67,yy+7,ic),self.text(99,yy+23,label,14,weight=600 if key==selected else 400)))
 if empty:self.text(67,380,'项目和聊天会显示在这里',12,self.mute)
 else:
  self.text(67,370,'置顶',12,self.mute,600);self.icon(69,391,'chat');self.text(100,407,'Dunlin C 的产品方向',13)
  self.text(67,458,'项目',12,self.mute,600);self.icon(246,444,'plus');self.text(66,493,'⌄',15,self.mute)
  self.link('17-project-settings',lambda:self.icon(84,478,'folder'));self.link('15-project-home',lambda:self.text(113,493,'Dunlin C',13,weight=500))
  for j,label in enumerate(['完善配置页面','梳理运行时职责','讨论模型接入']):
   yy=521+j*35
   if project and j==0:self.rect(76,yy-18,194,31,'#53617A' if self.dark else '#CEDFF4',8)
   self.link('18-project-chat',lambda yy=yy,label=label,j=j:self.text(92,yy+3,label,12,weight=600 if project and j==0 else 400))
   self.link('31-organize',lambda yy=yy:self.text(254,yy+3,'⋯',15,self.mute,anchor='end'))
  self.text(66,642,'›',18,self.mute);self.icon(84,626,'folder');self.text(113,642,'个人知识库',13)
  self.text(67,698,'最近聊天',12,self.mute,600);self.text(70,735,'为新项目写一段简介',13,self.mute);self.text(70,770,'本地模型配置说明',13,self.mute)
 self.link('20-archive',lambda:(self.icon(68,816,'archive'),self.text(99,831,'已归档',13,self.mute)))
 self.link('21-settings-general',lambda:(self.icon(68,878,'gear'),self.text(99,894,'设置…',13)));self.text(258,894,'⌘ ,',12,self.mute,anchor='end')
 self.text(318,139,title,16,weight=600)
 self.glass(1096,111,224,36,18)
 self.link('50-identities',lambda:self.text(1115,135,'● 陈舟 ▾',13,self.mute))
 self.line_(1200,121,1200,137,'#4F5865' if self.dark else '#CBD3E0')
 self.link('58-permissions',lambda:self.text(1220,135,'授权 2',13,self.mute))
 self.glass(1330,111,49,36,18);self.icon(1345,119,'dots');self.line_(286,162,1400,162)
def settings(self,active,title,desc):
 self.rect(40,98,1360,830,'#17191E' if self.dark else '#F7F8FA',22,self.line)
 sidebar_material(self,300)
 for i,c in enumerate(['#ED6A5E','#D8DADF','#D8DADF']):self.circle(65+i*20,122,6,c)
 self.text(70,178,'设置',22,weight=600)
 items=[('general','通用','21-settings-general'),('identity','身份与家庭','50-identities'),('providers','服务商','22-providers'),('models','模型','24-models'),('context','上下文压缩','77-compaction-settings'),('import','导入配置','25-config-import'),('skills','Skills','51-global-skills'),('extensions','插件','27-extensions'),('compat','DSH 兼容环境','68-compat-off'),('store','商店与来源','55-marketplace'),('theme','外观','45-themes'),('permissions','授权记录','58-permissions'),('privacy','权限与数据','26-privacy'),('media','语音与视频','46-media-settings'),('memory','记忆与知识库','49-memory-controls'),('history','聊天检索','86-history-index')]
 for i,(key,label,href) in enumerate(items):
  yy=204+i*40
  if key==active:self.rect(55,yy,231,33,'#CEDFF4',8)
  if key=='compat':
   if self.slug.startswith(('83-','84-','85-')):href=None
   elif self.slug in ['56b-plugin-market-ready','27-extensions','73-plugin-disabled','74-plugin-log']:href='70-compat-ready'
   elif self.slug in ['56c-plugin-market-old','72-compat-upgrade']:href='71-compat-outdated'
   elif self.slug.startswith(('68','69','70-','71-')):href=self.slug
  draw=lambda yy=yy,label=label,key=key:self.text(78,yy+22,label,13,weight=600 if key==active else 400)
  if href:self.link(href,draw)
  else:draw()
 self.text(73,885,'Dunlin C',12,self.mute);self.text(261,885,'⌘ ,',12,self.mute,anchor='end')
 self.text(355,169,title,24,weight=600);self.text(355,202,desc,13,self.mute);self.line_(355,229,1343,229)
def save(self):
 self.a.append('</svg>');(S/(self.slug+'.svg')).write_text(visible('\n'.join(self.a)))
 entry=dict(id=self.slug,title=visible(self.title),description=visible(self.subtitle),group=self.group)
 if any(p['id']==self.slug for p in PAGES):PAGES[next(i for i,p in enumerate(PAGES) if p['id']==self.slug)]=entry
 else:PAGES.append(entry)
SVG.__init__=modern_init;SVG.glass=glass;SVG.btn=button;SVG.shell=shell;SVG.settings=settings;SVG.save=save

old_text=SVG.text
def semantic_text(self,x,y,t,size=16,color=None,weight=400,anchor='start',mono=False):
 if color=='#007AFF':color='#73B5FF' if self.dark else '#005EBB'
 old_text(self,x,y,t,size,color,weight,anchor,mono)
SVG.text=semantic_text
