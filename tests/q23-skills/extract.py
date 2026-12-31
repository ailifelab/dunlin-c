from pathlib import Path
import sys,hashlib
base=Path('dunlin-copilot/macos/Sources/DunlinApp')
def part(file,*ranges):
    p=base/(file+'.swift')
    data=p.read_bytes()
    print(file,hashlib.sha256(data).hexdigest(),ranges, file=sys.stderr)
    lines=data.decode().splitlines()
    return '\n'.join('\n'.join(lines[i-1:j]) for i,j in ranges)
def ext(f,*r): return part('Extensions/'+f,*r)
# MCP 设置代码可能并行修复，按成员边界提取，保留完整方法。
mcp=ext('MCPSettingsView',(1,10000))
def section(start,end):
    i=mcp.index(start)
    return mcp[i:mcp.index(end,i)]
def member(file,prefix):
    lines=part(file,(1,100000)).splitlines()
    first,=[i for i,v in enumerate(lines) if v.startswith(prefix)]
    return '\n'.join(lines[first:lines.index('  }',first)+1])
chunks={
'Models':part('Providers/Models',(303,337),(486,524)),
'Workspace':member('Workspace/ProjectStore','  func workspaceRequest<')+'\n'+member('Workspace/WorkspaceStore','  nonisolated func decode<'),
'Skills':ext('SkillsView',(5,169)),
'Selection':ext('SkillsView',(645,672),(694,715),(731,747)),
'Import':ext('SkillsView',(676,680)),
'Manage':ext('SkillsView',(372,383),(392,400)),
'Share':ext('SkillSharingView',(5,36)),
'Export':ext('SkillSharingView',(57,60),(105,123),(136,149)),
'MCP':section('struct NativeMCPServer:', 'private extension TextEditor'),
'Server':section('  private var selectedNames:', '  var body: some View')+mcp[mcp.index('  private func load()'):mcp.rindex('}')],
'Catalog':ext('CatalogView',(6,118)),
'Install':ext('CatalogView',(295,305),(540,553),(604,621))
}
for name,pattern in [('CatalogDestination','CatalogView'),('ExtensionEngines','ExtensionsView')]:
    src=(base/'Extensions'/(pattern+'.swift')).read_text()
    start=src.index('struct '+name)
    chunks[name]=src[start:src.index('}',start)+1]
template=Path(__file__).with_name('Host.swift.in').read_text()
for name,body in chunks.items():
    assert '@'+name+'@' in template
    template=template.replace('@'+name+'@',body.replace('private var formHasChanges:', 'var formHasChanges:').replace('private func ','func ').replace('private struct Review','struct Review'))
print(template)
