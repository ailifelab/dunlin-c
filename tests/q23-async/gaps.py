"""只比较空档中段的原生定时与取消轮询，Python 心跳取全场。"""
import csv,json
from pathlib import Path
for f in ['timeout/sdk3-matrix/aux-control-limited','async/v3/paired/13-wait1600','async/v3/paired/14-wire']:
 p=Path('reports/q23')/f;rows=list(csv.DictReader((p/'timeline.csv').open()))
 print(f)
 for op in ['native.tick','cancel.poll']:
  t=[int(x['start_us']) for x in rows if x['operation']==op and 80000<int(x['start_us'])<1499000]
  print(op,len(t),max(b-a for a,b in zip(t,t[1:])))
 o=json.loads((p/'observation.json').read_text())
 print('single core %',100*o['cpuNs']/1000/(o['pythonReturnUs']-o['originUs']))
 print('heartbeat gap',max(b-a for a,b in zip(o['heartbeats'],o['heartbeats'][1:])))
