from pathlib import Path
from urllib.parse import urlparse,unquote
import json,xml.etree.ElementTree as ET,hashlib
from PIL import Image
D=Path(__file__).resolve().parent
pages=json.loads((D/'pages.json').read_text()); spec=json.loads((D/'specification.json').read_text())
assert len(pages)==113
assert len({p['id'] for p in pages})==113
ns='{http://www.w3.org/2000/svg}'
for p in pages:
 f=D/'svg'/(p['id']+'.svg');root=ET.parse(f).getroot()
 assert root.get('viewBox')=='0 0 1440 1000',f
 assert root.find(ns+'title') is not None and root.find(ns+'desc') is not None,f
 assert root.find('.//'+ns+'script') is None and root.find('.//'+ns+'foreignObject') is None,f
 for el in root.iter():
  for a,v in el.attrib.items():
   if a.endswith('href') and not v.startswith('#'):
    assert not urlparse(v).scheme,(f,v)
    assert (f.parent/v).is_file(),(f,v)
 im=Image.open(D/'previews'/(p['id']+'.svg.png'))
 assert im.size==(2880,2000),(p['id'],im.size)
 assert im.convert('L').getextrema()[0]<100,p['id']
 print('pass',p['id'],'xml, local links, rendered 2880x2000')
board=ET.parse(D/'dunlin-c-macos-design.svg').getroot();assert len(board.findall(ns+'svg'))==113
ids=[e.get('id') for e in board.iter() if e.get('id')];assert len(ids)==len(set(ids))
for el in board.iter():
 for a,v in el.attrib.items():
  if a.endswith('href'):assert (D/v).is_file(),v
for _,link,_ in spec['sources']:
 if not urlparse(link).scheme:assert (D/link).is_file(),link
assert all(x['status']=='unverified' for x in spec['requirements_proposal'])
assert '<img id="art"' in (D/'index.html').read_text()
print('pass combined SVG: 113 nested vector pages, unique IDs, resolved links')
print('pass architecture source links and proposed requirements remain unverified')
assert all('dunlin' not in (D/'svg'/(p['id']+'.svg')).read_text().lower() for p in pages)
assert 'dunlin' not in (D/'index.html').read_text().lower()
assert all('苹果' not in (D/'svg'/(p['id']+'.svg')).read_text() for p in pages)
assert all('望仔' not in (D/'svg'/(p['id']+'.svg')).read_text() and '旺仔' not in (D/'svg'/(p['id']+'.svg')).read_text() for p in pages)
print('pass branding: rendered SVG and gallery use Dunlin C only')
print('LIMIT: design structure/render checks only; no app/runtime/model validation')
