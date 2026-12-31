"""核对各时钟及原版计时来源，展开最慢样本，保留原压缩包。"""
from pathlib import Path
import json,csv,zipfile,hashlib
r=Path('reports/q23/async/long')
assert (r/'series.log').read_text().endswith('complete 0\n')
sources=json.loads((r/'sources.json').read_text())
assert sources==json.loads((r.parent/'v3/sources.json').read_text())
print('same source hashes',len(sources))
rows=list(csv.DictReader((r/'summary.csv').open()))
assert len(rows)==300 and all(x['rc']=='0' for x in rows)
assert sum(x['mode']=='full' for x in rows)==6
for x in rows:
    assert int(x['gap'])==int(x['trace'])-int(x['read_end'])
    assert int(x['fourth'])<=int(x['read_end'])+1
    assert int(x['fifth'])>=int(x['trace'])-1
    assert int(x['request'])<int(x['handler'])
print('same first frame lengths',set(x['bytes'] for x in rows))
print('thresholds',[(b,sum(int(x['gap'])>=b for x in rows)) for b in (3000,5000,10000,20000,100000,1000000)])
print('archive size',sum(p.stat().st_size for p in (r/'series').glob('*.zip')))
for key in ['gap','fs_max','proj_wall_minus_cpu','plan_wall','trace_wall','commit_request']:
    x=max(rows,key=lambda row:int(row[key]))
    print('maximum',key,x[key],x['index'],x['thread'],x['fs_op'])
chosen=sorted(rows,key=lambda x:-int(x['gap']))[:5]
for x in chosen:
    i=int(x['index'])
    folder=r/'slowest'/f'{i:03}'
    folder.mkdir(parents=True,exist_ok=True)
    with zipfile.ZipFile(r/'series'/f'{i//10*10:03}.zip') as z:
        for name in z.namelist():
            if name.startswith(f'{i:03}/'):
                p=folder/Path(name).name
                if not p.exists():p.write_bytes(z.read(name))
                assert p.read_bytes()==z.read(name)
    print('case',i,'sha256',hashlib.sha256((folder/'spans.csv').read_bytes()).hexdigest())
