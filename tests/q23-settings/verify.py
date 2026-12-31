"""只校验已有日志与输入，单独核对就绪版本，避免把别的批次算入。"""
from run import out,repo,cli,sdk,sha,lead
import json,re
root=out.parent
manifest=root/'SHA256SUMS'
assert sha(cli) in (lead/'mac1.ready').read_text()
assert sha(sdk) in (lead/'sdk1.ready').read_text()
for line in (out/'start.sha256').read_text().splitlines():
    digest,path=line.split('  ',1)
    assert sha(repo/path)==digest,path
for line in (out/'compile.log').read_text().splitlines():
    if line.startswith('source '):
        _,digest,path=line.split()
        assert sha(repo/path)==digest,path
for log in [*out.glob('mac1-*.log'),*out.glob('extra-*.log')]:
    lines=log.read_text().splitlines()
    assert lines[-1]=='exit 0'
    digest,path=lines[3].split(' ',1)
    assert sha(repo/path)==digest,path
rows=json.loads((root/'rows.json').read_text())
assert len(rows)==7 and len({r['id'] for r in rows})==7
for r in rows:
    assert set(r)==set('id cli gui status evidence limits'.split())
    assert all((repo/path).is_file() for path in r['evidence'])
for name in re.findall(r'\]\(([^)]+)\)',(root/'REPORT.md').read_text()):
    assert (root/name).is_file(),name
print([(r['id'],r['status']) for r in rows])
files={p for d in (root,repo/'tests/q23-settings') for p in d.rglob('*')
       if p.is_file() and '.work' not in p.parts and p!=manifest}
manifest.write_text(''.join(sha(p)+'  '+str(p.relative_to(repo))+'\n' for p in sorted(files)))
print('PASS 产物和 Swift 输入哈希、脚本哈希、七组结果和证据文件',len(files))
