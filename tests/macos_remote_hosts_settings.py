"""Identity-local registration and validation; no network or key file reads."""
import ctypes as C,json,os,sys
from pathlib import Path
from desktop_skill_draft_management import SDK,wire
sdk=SDK(Path(sys.argv[1]));root=Path(sys.argv[2]).resolve();root.mkdir(mode=0o700);lib=sdk.lib
lib.dc_bind_identity.argtypes=[C.c_void_p,C.c_char_p];lib.dc_bind_identity.restype=C.c_int
catalog=lib.dc_identity_open(os.fsencode(root));assert catalog
reply=sdk.take(lib.dc_identity_request(catalog,wire(dict(op='create',id='second',name='S1 second owned identity',kind='person',members=[]))));assert reply['ok'];entries=reply['data'];rows=[]
local=next(x for x in entries if x['id']=='local');second=next(x for x in entries if x['id']=='second')
def opened(person):
 s=lib.dc_open(os.fsencode(person['directory']));assert s and lib.dc_bind_identity(s,person['id'].encode());return s
s=opened(local);fields=dict(name='fixture-host',host='127.0.0.1',port=2222,user='fixture-only-not-a-real-account',identity='/nonexistent/fixture/private-key',known_hosts='/nonexistent/fixture/known_hosts')
a=sdk.get(s,'remote_hosts.save',host=fields,expectedRevision=0);assert a['revision']>0
rows.append(dict(case='save-paths-only',result=a))
assert sdk.get(s,'remote_hosts.list')==[a]
for label,patch in [('missing-known',dict(known_hosts='')),('free-option',dict(host='-oProxyCommand=x')),('identity-expansion',dict(identity='~/.ssh/id_ed25519')),('known-expansion',dict(known_hosts='$HOME/.ssh/known_hosts')),('bad-port',dict(port=65536)),('zero-port',dict(port=0)),('embedded-user',dict(host='other@host')),('arbitrary-flag',dict(extra='-oProxyCommand=x'))]:
 reply=sdk.request(s,'remote_hosts.save',host=dict(fields,**patch),expectedRevision=a['revision']);assert not reply['ok'],(label,reply);rows.append(dict(case=label,result=reply))
reply=sdk.request(s,'remote_hosts.save',host=fields,expectedRevision=0);assert not reply['ok'];rows.append(dict(case='stale-write-denied',result=reply))
config=sdk.get(s,'config.list');assert 'fixture-host' not in json.dumps(config) and fields['identity'] not in json.dumps(config),config
rows.append(dict(case='provider-config-does-not-export-hosts',pass_=True))
lib.dc_close(s)
# Real identity catalog switches and store binding; no sharing of registration.
reply=sdk.take(lib.dc_identity_request(catalog,wire(dict(op='select',id='second',epoch=local['epoch']))));assert reply['ok'],reply
second=next(x for x in reply['data'] if x['id']=='second')
s=opened(second);assert sdk.get(s,'remote_hosts.list')==[];rows.append(dict(case='second-identity-empty',pass_=True));lib.dc_close(s)
reply=sdk.take(lib.dc_identity_request(catalog,wire(dict(op='select',id='local',epoch=second['epoch']))));assert reply['ok'],reply
s=opened(local);assert sdk.get(s,'remote_hosts.list')==[a]
sdk.get(s,'remote_hosts.remove',name='fixture-host',expectedRevision=a['revision']);assert sdk.get(s,'remote_hosts.list')==[]
b=sdk.get(s,'remote_hosts.save',host=fields,expectedRevision=0);assert b['revision']>a['revision'];rows.append(dict(case='delete-recreate-does-not-reuse-revision',pass_=True));lib.dc_close(s);lib.dc_identity_close(catalog)
print(json.dumps(rows,indent=2))
