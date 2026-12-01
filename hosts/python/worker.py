#!/usr/bin/env python3
"""Python extension RPC adapter with optional Linux policy enforcement."""
import base64
import os,sys,json,importlib.util,socket,traceback
from pathlib import Path
from threading import local
output=sys.stdout
sys.stdout=sys.stderr
plugins={};commands={};contributions={}
nonce = os.environ['DUNLIN_WORKER_NONCE']
resource_socket = socket.socket(fileno=3) if os.environ.get('DUNLIN_NATIVE_FD') == '3' else None
resource_reader = resource_socket.makefile('rb') if resource_socket else None
resource_scope = local()
resource_sequence = 0
sandbox_root = None
managed_runtime_digest = None


def enforce_linux_sandbox(package, home):
    # -I/-S exclude inherited import paths. Resolve this trusted adjacent
    # bootstrap module explicitly before applying the syscall and file policy.
    script = Path(__file__).resolve().with_name('sandbox_linux.py')
    spec = importlib.util.spec_from_file_location('dunlin_linux_sandbox', str(script))
    if spec is None or spec.loader is None:
        return False
    policy = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(policy)
    return policy.enforce(package, home)


def verify_sandbox():
    try:
        descriptor = os.open('/dev/null', os.O_WRONLY)
    except PermissionError:
        pass
    else:
        os.close(descriptor)
        return False
    try:
        with socket.socket(socket.AF_INET, socket.SOCK_STREAM) as probe:
            probe.bind(('127.0.0.1', 0))
    except PermissionError:
        return True
    return False


def configure_permission_model(arguments):
    global sandbox_root, managed_runtime_digest
    if not arguments:
        return 'trusted-full-host'
    if len(arguments) == 2 and arguments[0] == '--managed' and sys.platform == 'darwin':
        worker = Path(__file__).resolve()
        driver_name = ('dunlin-python-recovery-trial.py'
                       if worker.name == 'dunlin-python-worker.py' else 'recovery_trial.py')
        try:
            spec = importlib.util.spec_from_file_location(
                'dunlin_runtime_identity', str(worker.with_name('runtime_identity.py')))
            if spec is not None and spec.loader is not None:
                verifier = importlib.util.module_from_spec(spec)
                spec.loader.exec_module(verifier)
                managed_runtime_digest = verifier.verify_runtime(arguments[1], worker, worker.with_name(driver_name))
                return 'trusted-full-host'
        except (AttributeError, ImportError, OSError, ValueError):
            pass
        return 'unavailable'
    if len(arguments) != 3 or arguments[0] != '--sandboxed':
        return 'unavailable'
    package, home = arguments[1:]
    if sys.platform != 'linux' or sys.version_info < (3, 8):
        return 'unavailable'
    try:
        if enforce_linux_sandbox(package, home) and verify_sandbox():
            sandbox_root = package
            return 'sandboxed'
    except (AttributeError, ImportError, OSError, ValueError):
        pass
    return 'unavailable'


def resource_request(owner, method, handle, **arguments):
    global resource_sequence
    scope = getattr(resource_scope, 'active', None)
    if not scope or owner != scope[0] or handle not in scope[2]:
        raise ValueError('resource unavailable')
    rpc_id = scope[1]
    resource_sequence += 1
    frame = dict(protocol='dunlin.native.call', major=1, nonce=nonce, sequence=resource_sequence,
                 rpcId=rpc_id, method=method, arguments=dict(arguments, owner=owner, handle=handle))
    resource_socket.sendall((json.dumps(frame, separators=(',', ':')) + '\n').encode())
    line = resource_reader.readline(1048577)
    if len(line) > 1048576 or not line.endswith(b'\n'):
        raise RuntimeError('resource channel disconnected')
    response = json.loads(line)
    if (response.get('protocol'), response.get('major'), response.get('nonce'),
            response.get('sequence'), response.get('rpcId')) != (
                'dunlin.native.reply', 1, nonce, resource_sequence, rpc_id):
        raise RuntimeError('resource reply mismatch')
    result = response['result']
    if not result['ok']:
        raise ValueError(result['error'])
    return result.get('data')


def write(value):output.write(json.dumps(value,ensure_ascii=False,separators=(',',':'))+'\n');output.flush()
def descriptor_valid(d):
 if not isinstance(d,dict) or d.get('kind') not in ['command','settings','sidebar','theme']:return False
 def text(v,limit):return isinstance(v,str) and bool(v) and len(v.encode())<=limit and '\0' not in v
 for key in ['title','name','body','command','scheme']:
  if key in d and not text(d[key],16384 if key=='body' else 256):return False
 for key,fields in [('actions',['id','title','command']),('sections',['id','title','body'])]:
  if key not in d:continue
  if not isinstance(d[key],list) or len(d[key])>32:return False
  ids=set()
  for row in d[key]:
   if not isinstance(row,dict) or any(not text(row.get(k),8192 if k=='body' else 256) for k in fields) or row['id'] in ids:return False
   ids.add(row['id'])
 return d['kind']!='command' or text(d.get('command'),128)
class API:
 def __init__(self,owner):self.owner=owner
 def resources(self):
  """Return (handle, size) pairs granted to the current command."""
  scope=getattr(resource_scope,'active',None)
  if not scope or scope[0] != self.owner:return ()
  return tuple(scope[2].items())
 def read_resource(self,handle,offset,length):
  """Return a bounded bytes chunk. A read at exactly the end returns b''."""
  value=resource_request(self.owner,'resources.readChunk',handle,offset=offset,length=length)
  return base64.b64decode(value['base64'],validate=True)
 def release_resource(self,handle):
  """Release one grant before the command returns."""
  resource_request(self.owner,'resources.release',handle)
  del resource_scope.active[2][handle]
 def register_command(self,name,handler):
  if not isinstance(name,str) or len(name)>128 or not callable(handler):raise ValueError('invalid command')
  key=self.owner+':'+name
  if key in commands:raise ValueError('duplicate command')
  commands[key]=(self.owner,handler);return key
 def contribute(self,name,descriptor):
  if not descriptor_valid(descriptor) or not isinstance(name,str) or not name or len(name)>128:raise ValueError('invalid contribution')
  if len(json.dumps(descriptor).encode())>32768:raise ValueError('oversize contribution')
  key=self.owner+':'+name
  if key in contributions:raise ValueError('duplicate contribution')
  contributions[key]=dict(descriptor,id=key,plugin=self.owner);return key

def deactivate(params):
 owner=params['id'];plugin=plugins.pop(owner,None)
 try:
  if plugin is not None and callable(getattr(plugin,'dispose',None)):plugin.dispose()
 finally:
  for key in list(commands):
   if commands[key][0]==owner:del commands[key]
  for key in list(contributions):
   if contributions[key]['plugin']==owner:del contributions[key]
 return {'state':'inactive'}
def activate(params):
 owner=params['id'];root=Path(params['root']).resolve();entry=(root/params['entry']).resolve()
 if root not in entry.parents or owner in plugins:raise ValueError('invalid activation')
 if sandbox_root is not None and str(root)!=sandbox_root:raise ValueError('invalid sandbox package')
 spec=importlib.util.spec_from_file_location('dunlin_'+owner,entry)
 if spec is None or spec.loader is None:raise ValueError('invalid module')
 plugin=importlib.util.module_from_spec(spec)
 try:spec.loader.exec_module(plugin);plugin.activate(API(owner),params.get('config',{}));plugins[owner]=plugin
 except BaseException:deactivate({'id':owner});raise
 return {'id':owner,'state':'active'}
def command(params,rpc_id):
 owner,handler=commands.get(params['command'],(None,None))
 if owner!=params.get('plugin') or handler is None:raise ValueError('unknown command')
 descriptor=params.get('dunlinResources')
 if descriptor is None:return handler(params.get('arguments',{}))
 if not resource_socket or descriptor.get('owner')!=owner:raise ValueError('invalid resource owner')
 handles={row['handle']:row['bytes'] for row in descriptor['handles']}
 resource_scope.active=owner,rpc_id,handles
 try:return handler(params.get('arguments',{}))
 finally:
  del resource_scope.active
methods={
 'system.info':lambda _:{'kind':'python','version':'.'.join(map(str,sys.version_info[:3])),'permissionModel':permission_model},
 'plugins.activate':activate,'plugins.deactivate':deactivate,'plugins.command':command,
 'plugins.contributions':lambda _:list(contributions.values()),'plugins.list':lambda _:list(plugins)
}
permission_model=configure_permission_model(sys.argv[1:])
runtime={'kind':'python','version':'.'.join(map(str,sys.version_info[:3])),'resourceChannel':1 if resource_socket else 0,'permissionModel':permission_model}
if managed_runtime_digest:
    runtime['managedRuntimeDigest'] = managed_runtime_digest
write({'protocol':'dunlin.worker','major':1,'nonce':nonce,'methods':list(methods) if permission_model!='unavailable' else [],'runtime':runtime})
if permission_model=='unavailable':
    # Keep the resource channel open while the launcher reads the refusal.
    # The launcher then closes the RPC socket. Never dispatch a request here.
    os.read(sys.stdin.fileno(), 1)
    sys.exit(77)
for line in sys.stdin:
 if len(line.encode())>1048576:sys.exit(73)
 request=None
 try:
  request=json.loads(line)
  if request.get('jsonrpc')!='2.0' or not isinstance(request.get('id'),int) or request.get('method') not in methods:raise ValueError('invalid request')
  method=request['method'];params=request.get('params',{})
  result=command(params,request['id']) if method=='plugins.command' else methods[method](params)
  write({'jsonrpc':'2.0','id':request['id'],'result':result})
 except BaseException as error:
  write({'jsonrpc':'2.0','id':request.get('id') if isinstance(request,dict) else None,'error':{'code':-32603,'message':'Plugin execution failed','diagnostic':'\n'.join([type(error).__name__[:128]]+[Path(frame.filename).name[:128]+':'+str(frame.lineno) for frame in traceback.extract_tb(error.__traceback__,limit=8)])[:2048]}})
for owner in list(plugins):deactivate({'id':owner})
