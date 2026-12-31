from pathlib import Path
import hashlib,json
lead=Path('reports/q23/lead')
from os import getuid
from pwd import getpwuid
app=(Path(getpwuid(getuid()).pw_dir) / "Library/Developer/Xcode/DerivedData/DunlinCopilot-gavzkqymwvtxlgekbndwqoaqdeya/Build/Products/Debug/Dunlin Copilot.app/Contents")
for name,root in [('mac2',app),('sdk3',Path('.'))]:
 for l in (lead/(name+'.ready')).read_text().splitlines():
  if len(l)<66:continue
  digest,path=l.split('  ',1)
  p=root/path
  actual=hashlib.sha256(p.read_bytes()).hexdigest()
  print(actual,p)
  assert actual==digest
a,b=[json.loads((lead/('mac2-'+x+'.json')).read_text()) for x in ('before','after')]
delta=[k for k in a.keys()|b.keys() if a.get(k)!=b.get(k)]
print('manifest delta',delta)
assert all(k.startswith('tests/q23-timeout/') for k in delta)
