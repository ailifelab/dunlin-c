# -*- coding: utf-8 -*-
from pathlib import Path
import json
D=Path(__file__).resolve().parent
s=json.loads((D/'specification-v5-base.json').read_text())
s['title']='Dunlin C macOS · 架构与界面 V5.1'
s['revision']='DUNLIN-C-MACOS-DESIGN-20261107-V5.1'
s['assumptions'][0]='索引设计已获用户确认：独立C底层模块，默认本地异步处理。本轮修正UI范围，恢复V4整体美术风格，仅去掉两栏交界处的竖向亮带及分隔描边。保留V5检索页面与架构，没有运行时或应用开发。'
for r in s['scope_changes']:
 if r[0]=='V5 边界视觉':
  r[:]=['V5.1 边界视觉纠正','V5将整块侧栏改为中性实色超出了用户要求。现恢复V4侧栏与工具栏材质、配色、控件和布局；侧栏用单一连续材质绘制，删除重复窄条和竖向描边。']
 if r[0]=='V5 本地索引':r[0]='已确认 · 本地索引'
for r in s['native_design']:
 if r[0]=='V5 侧栏修订':
  r[:]=['V5.1 仅去掉交界亮带','恢复V4相同渐变色标、透明度、范围和工具栏外观。侧栏合成一个左侧圆角、右侧齐边的路径，避免窄矩形从头重画渐变；不再额外画交界竖线。其余美术方向保留。']
s['local_history_index'][0]=['用户已确认的方向','索引按V5方案做成独立C底层模块，默认本地异步处理。文本分析、检索与压缩预处理不依赖UI、DSH或Python；默认每轮不调用模型。此为已确认的设计决策，运行行为、性能和语义质量仍待实现验证。']
s['implementation_phases'][0]=['0 · 本轮','V5.1保留113张SVG，恢复原美术风格并只移除交界亮带。记录索引设计确认，产品行为尚未实现或验证。']
(D/'specification.json').write_text(json.dumps(s,ensure_ascii=False,indent=2))
print('V5.1: index design accepted; all product acceptance checks remain unverified')
