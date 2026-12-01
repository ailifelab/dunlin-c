#!/usr/bin/env python3
"""Add the user-requested tool page without rewriting approved v5.1 boards."""
from pathlib import Path
import hashlib
import json
import xml.etree.ElementTree as E

root=Path(__file__).resolve().parents[1]
design=root/'dunlin-copilot/macos/design/2026-11-07-v5.1'
out=design/'supplement';(out/'svg').mkdir(parents=True,exist_ok=True)
ns='http://www.w3.org/2000/svg';E.register_namespace('',ns);E.register_namespace('xlink','http://www.w3.org/1999/xlink')
pages=[]
for dark,source in [(False,'18-project-chat'),(True,'30-dark-chat')]:
 source_file=design/'svg'/f'{source}.svg';board=E.parse(source_file).getroot()
 # NSImage's vector rasterizer omits SVG anchor containers. These reference
 # boards are standalone; preserve their graphics as groups for faithful export.
 for element in board.iter(f'{{{ns}}}a'):
  element.tag=f'{{{ns}}}g';element.attrib.pop('href',None);element.attrib.pop('{http://www.w3.org/1999/xlink}href',None)
 ink='#F4F5F7' if dark else '#202124';mute='#9EA4AE' if dark else '#727780';bg='#101113' if dark else '#FFFFFF';panel='#1B1D21' if dark else '#F5F6F8';line='#30343C' if dark else '#E3E6EB';selection='#253E5E' if dark else '#EAF2FF'
 slug='89-tool-records-'+('dark' if dark else 'light')
 for e in board.iter(f'{{{ns}}}text'):
  if e.get('x')=='40' and e.get('y')=='73':e.text='80 / 工具执行记录 · '+('科技黑' if dark else '科技白')
  if e.get('x')=='40' and e.get('y')=='966':e.text='V5.1 补充：独立工作区页面；聊天卡片定位调用，记录不依赖性能轨迹开关。示例数据。'
  if e.get('x')=='1400' and e.get('y')=='966':e.text=slug
 board.find(f'{{{ns}}}title').text='Dunlin C · 独立工具执行记录'
 board.find(f'{{{ns}}}desc').text='用户 2026-11-08 补充的工具记录页；沿用确认稿侧栏、材质、配色，未重绘已批准的113张页面。'
 defs=board.find(f'{{{ns}}}defs');clip=E.SubElement(defs,f'{{{ns}}}clipPath',{'id':'tool-page-clip'});E.SubElement(clip,f'{{{ns}}}rect',dict(x='40',y='98',width='1360',height='830',rx='22'))
 g=E.SubElement(board,f'{{{ns}}}g',{'clip-path':'url(#tool-page-clip)'})
 def rect(x,y,w,h,fill=bg,r=0,stroke=None):
  a=dict(x=str(x),y=str(y),width=str(w),height=str(h),fill=fill,rx=str(r))
  if stroke:a['stroke']=stroke
  return E.SubElement(g,f'{{{ns}}}rect',a)
 def text(x,y,value,size=14,color=ink,weight=400,mono=False):
  a={'x':str(x),'y':str(y),'fill':color,'font-size':str(size),'font-weight':str(weight),'font-family':'SFMono-Regular, Menlo, monospace' if mono else '-apple-system, PingFang SC, Helvetica Neue, sans-serif'}
  e=E.SubElement(g,f'{{{ns}}}text',a);e.text=value;return e
 def rule(x1,y1,x2,y2):E.SubElement(g,f'{{{ns}}}path',dict(d=f'M{x1} {y1} L{x2} {y2}',fill='none',stroke=line))
 rect(286,98,1114,830);rect(286,98,1114,62,'url(#toolbarD)' if dark else 'url(#toolbarL)')
 text(318,138,'完善配置页面',17,weight=600);text(1136,137,'本机身份  ▾',13,color=mute);text(1250,137,'授权记录',13,color=mute)
 rect(318,174,324,32,panel,9)
 rect(426,176,106,28,selection,7)
 text(353,196,'聊天',13,color=mute);text(452,196,'工具记录',13,weight=600);text(555,196,'运行轨迹',13,color=mute)
 text(318,250,'工具执行记录',22,weight=600);text(1270,249,'↻  刷新',13,color=mute)
 rect(318,273,700,34,panel,8,stroke=line);text(332,295,'⌕  查找工具、文件、命令或结果',13,color=mute)
 rect(1030,273,150,34,panel,8,stroke=line);text(1044,295,'全部状态  ▾',13,color=mute)
 rule(286,326,1400,326);rule(912,326,912,928)
 calls=[('write_file','Sources/SettingsView.swift','已完成','34 ms','#4DA56D'),('shell','swift build','执行失败','1.27 s','#D28A37'),('read_file','Sources/SettingsView.swift','已完成','2 ms','#4DA56D'),('write_file','Sources/SettingsView.swift','等待授权','尚未执行','#638ECB')]
 for i,(name,target,status,duration,color) in enumerate(calls):
  y=354+i*111
  if i==0:rect(286,327,626,110,selection)
  text(313,y+8,'›',19,color=color);text(346,y+8,name,14,weight=600,mono=True);text(797,y+8,status,12,color=color)
  text(346,y+36,target,12,color=mute,mono=True);text(346,y+62,'回合 2f90bac1  ·  '+duration,11,color=mute)
  rule(346,y+84,912,y+84)
 text(940,366,'write_file',16,weight=600,mono=True);text(1295,366,'已完成',12,color='#4DA56D')
 rect(936,386,436,30,panel,7);rect(938,388,83,26,selection,5)
 for x,label in [(956,'概览'),(1042,'参数'),(1128,'结果'),(1214,'定义'),(1300,'时间')]:text(x,407,label,12,color=ink if label=='概览' else mute)
 text(940,454,'结果提交',12,color=mute);text(1140,454,'已持久保存',12)
 text(940,485,'对话授权',12,color=mute);text(1140,485,'仅允许这一次 · 已结束',12)
 text(940,530,'参数',14,weight=600);rect(936,546,436,112,panel,8)
 for i,line_text in enumerate(['{','  "path": "Sources/SettingsView.swift",','  "expected_sha256": "b0d4…",','  "text": "…完整原文可在参数页查看…"','}']):text(951,567+i*18,line_text,11,mono=True)
 text(940,695,'结果',14,weight=600);rect(936,710,436,62,panel,8);text(951,735,'文件修改已提交。',12);text(951,756,'当前内容与回执目标哈希匹配。',11,color=mute)
 rule(936,833,1372,833);text(940,864,'聊天原文 ↗',12,color='#638ECB');text(1250,864,'关联轨迹 ↗',12,color='#638ECB')
 rect(940,880,432,32,panel,8,stroke=line);text(1030,902,'查看文件差异与回退…',13)
 E.indent(board,space=' ');target=out/'svg'/f'{slug}.svg';E.ElementTree(board).write(target,encoding='utf-8',xml_declaration=True)
 pages.append(dict(id=slug,path=str(target.relative_to(root)),sha256=hashlib.sha256(target.read_bytes()).hexdigest(),base=str(source_file.relative_to(root)),base_sha256=hashlib.sha256(source_file.read_bytes()).hexdigest()))
(out/'manifest.json').write_text(json.dumps(dict(version='v5.1 user-requested supplement',request='2026-11-08 dedicated tool records page; inspect actual DSH UI',scope='Reference layout supplement, not evidence that the running native UI already matches every detail.',pages=pages),indent=2)+'\n')
print('\n'.join(p['path'] for p in pages))
