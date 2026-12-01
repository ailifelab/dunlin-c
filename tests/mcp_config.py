#!/usr/bin/env python3
"""Static generic bundle import: every JS tag denied, no plugin adaptation."""
import ctypes as C,json,pathlib,sys,tempfile
lib=C.CDLL(str(pathlib.Path(sys.argv[1]).resolve()));lib.dc_mcp_import_patch.argtypes=[C.c_char_p]*3;lib.dc_mcp_import_patch.restype=C.c_void_p;lib.dc_free.argtypes=[C.c_void_p]
manifest={'name':'owned-external-plugin','version':'1.0.0','dsh':{'bundle':{'patch':'./cordis.patch.yml'}}}
def parse(source,bindings=None,package=None):
 p=lib.dc_mcp_import_patch(json.dumps(package or manifest).encode(),source.encode(),json.dumps(bindings or {}).encode());assert p
 try:return json.loads(C.string_at(p))
 finally:lib.dc_free(p)
source="""- insert:
    - id: owned-mcp
      name: '@deepseek-ai/dsh-mcp-client'
      config:
        serverName: owned
        transport: stdio
        command: /usr/bin/owned-external-server
        args: [mcp]
        env: {}
        failOnStartupError: false
"""
r=parse(source,{'cwd':'/owned'});assert r['ok'] and r['data']==[{'serverName':'owned','enabled':False,'transport':'stdio','command':'/usr/bin/owned-external-server','args':['mcp'],'env':{},'cwd':'/owned','toolCallTimeoutMs':15000}],r
for expression in ['process.execPath','"require(\'fs\').writeFileSync(\'/tmp/never-created\',\'bad\')"']:
 r=parse(source.replace('/usr/bin/owned-external-server','!!js '+expression),{'cwd':'/owned'});assert not r['ok'] and r['error']=='mcp_bundle_expressions_not_supported',r
assert not parse(source)['ok'],'missing explicit cwd must not expand ambient environment'
assert not parse(source.replace('transport: stdio','transport: unsupported'),{'cwd':'/owned'})['ok']
assert not parse(source.replace('serverName: owned','serverName: ../escape'),{'cwd':'/owned'})['ok']
assert not parse(source+source,{'cwd':'/owned'})['ok'],'duplicate namespaces must reject'
assert not parse('- override: {id: owned-mcp}',{'cwd':'/owned'})['ok'],'unresolved patch layers must reject'
bad=dict(manifest);bad['dsh']={'bundle':{'patch':'../../outside'}};assert not parse(source,{'cwd':'/owned'},bad)['ok']
print('PASS generic static MCP insert configuration, explicit bindings, disabled import, duplicate/invalid namespace and unresolved-layer rejection; every JS expression denied, no external plugin-specific code or runtime')
