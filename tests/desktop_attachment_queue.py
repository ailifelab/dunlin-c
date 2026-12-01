#!/usr/bin/env python3
"""Actual C persistent multi-file queue, canonical individual sources and model effects."""
import ctypes as C,json,pathlib,tempfile,sys,http.server,threading,struct,zlib,base64
from desktop_fixture_sqlite import isolated_sqlite as sqlite3
l=C.CDLL(str(pathlib.Path(sys.argv[1]).resolve()));P=C.c_void_p;S=C.c_char_p
for n,a,r in [('dc_open',[S],P),('dc_close',[P],None),('dc_free',[P],None),('dc_add_chat',[P,S,S,S],C.c_int),('dc_delete_chat',[P,S],C.c_int),('dc_workspace_request',[P,S],P),('dc_read_view',[S,S],P),('dc_messages',[P,S],P),('dc_run_message_with_secret',[P,S,S,S,P,S,S,C.POINTER(C.c_int)],P)]:f=getattr(l,n);f.argtypes=a;f.restype=r
requests=[]
class Peer(http.server.BaseHTTPRequestHandler):
 def log_message(self,*a):pass
 def do_POST(self):
  requests.append(json.loads(self.rfile.read(int(self.headers['Content-Length']))));raw=json.dumps(dict(choices=[dict(message=dict(role='assistant',content='Owned multi-file context received'),finish_reason='stop')])).encode();self.send_response(200);self.send_header('Content-Length',str(len(raw)));self.end_headers();self.wfile.write(raw)
server=http.server.HTTPServer(('127.0.0.1',0),Peer);threading.Thread(target=server.serve_forever,daemon=True).start()
def value(p):
 assert p
 try:return json.loads(C.string_at(p))
 finally:l.dc_free(p)
def chunk(t,b):return struct.pack('>I',len(b))+t+b+struct.pack('>I',zlib.crc32(t+b))
png=b'\x89PNG\r\n\x1a\n'+chunk(b'IHDR',struct.pack('>IIBBBBB',1,1,8,6,0,0,0))+chunk(b'IDAT',zlib.compress(b'\0\x17\x2a\x63\xff'))+chunk(b'IEND',b'')
with tempfile.TemporaryDirectory(prefix='dunlin-queue-') as tmp:
 root=pathlib.Path(tmp);data=root/'data';data.mkdir(mode=0o700);work=root/'work';work.mkdir();files=root/'files';files.mkdir();a=files/'first.txt';a.write_text('owned-alpha-marker');b=files/'second.txt';b.write_text('owned-beta-marker');image=files/'image.png';image.write_bytes(png);h=l.dc_open(str(data).encode());assert h;assert l.dc_add_chat(h,b'chat',b'owned',str(work).encode());assert l.dc_add_chat(h,b'other',b'owned other',str(work).encode())
 def req(op,**kw):return value(l.dc_workspace_request(h,json.dumps(dict(op=op,chat='chat',**kw)).encode()))
 def pending():
  r=value(l.dc_read_view(str(data).encode(),b'{"op":"attachments.pendingList","chat":"chat"}'));assert r['ok'],r;return r['data']
 def send(cfg):
  committed=C.c_int();r=value(l.dc_run_message_with_secret(h,b'chat',json.dumps(cfg).encode(),b'Compare all owned attachments.',None,b'',None,C.byref(committed)));return r,committed.value
 try:
  assert pending()['items']==[]
  binary=files/'archive.bin';opaque=b'\0\x81\xff\x07local-binary';binary.write_bytes(opaque)
  preview=req('attachments.previewFile',path=str(binary),format='file')
  assert preview['ok'] and base64.b64decode(preview['data']['dataURL'].split(',',1)[1])==opaque
  for file in [a,b,image]:
   r=req('attachments.queueFile',path=str(file),format='png' if file==image else 'text');assert r['ok'],r
  queued=req('attachments.queueFile',path=str(binary),format='file');assert queued['ok'],queued
  old=pending();assert [x['name'] for x in old['items']]==['first.txt','second.txt','image.png','archive.bin']
  assert not req('attachments.queueFile',path=str(work),format='text')['ok'];assert pending()==old
  first=old['items'][0]
  read=req('attachments.readQueued',id=first['id']);assert read['ok'] and read['data']['text']=='owned-alpha-marker'
  binary_read=req('attachments.readQueued',id=queued['data']['id'])
  assert binary_read['ok'] and base64.b64decode(binary_read['data']['dataURL'].split(',',1)[1])==opaque
  cross=value(l.dc_workspace_request(h,json.dumps(dict(op='attachments.readQueued',chat='other',id=first['id'])).encode()));assert not cross['ok']
  assert not req('attachments.removeQueued',id=first['id'],revision='0'*64)['ok'];assert pending()==old
  l.dc_close(h);h=l.dc_open(str(data).encode());assert h and pending()==old
  cfg=dict(base_url=f'http://127.0.0.1:{server.server_port}/v1',model='fixture',protocol='chat',stream=False,desktop_tools='noTools')
  denied,committed=send(cfg);assert denied['status']!='completed' and not committed and not requests and pending()==old
  cfg['desktop_attachment_queue']=old['revision'];denied,committed=send(cfg);assert denied['status']!='completed' and not committed and not requests and pending()==old,'Image capability rejection lost queue'
  cfg['desktop_input_modalities']=['text','image']
  with sqlite3.connect(data/'conversations.sqlite') as db:db.execute("CREATE TRIGGER queue_owned_fault BEFORE INSERT ON attachment_messages BEGIN SELECT RAISE(ABORT,'owned queue bind failure');END")
  denied,committed=send(cfg);assert denied['status']!='completed' and not committed and not requests and pending()==old,'Failed bind did not roll back all input/queue'
  with sqlite3.connect(data/'conversations.sqlite') as db:
   assert db.execute("SELECT state IS NULL FROM chats WHERE id='chat'").fetchone()[0]
   db.execute('DROP TRIGGER queue_owned_fault')
  result,committed=send(cfg);assert result['status']=='completed' and committed and len(requests)==1,(result,committed,requests)
  wire=json.dumps(requests[0]['messages']);assert 'owned-alpha-marker' in wire and 'owned-beta-marker' in wire and 'data:image/png;base64,' in wire,wire
  assert 'archive.bin' in wire and base64.b64encode(opaque).decode() not in wire
  assert str(a) not in wire and str(b) not in wire,'Attachment drag leaked absolute path as input'
  assert pending()['items']==[]
  messages=value(l.dc_messages(h,b'chat'));attachments=[x['attachment'] for x in messages if x.get('attachment')];assert len(attachments)==4, messages
  assert [x['name'] for x in attachments]==['first.txt','second.txt','image.png','archive.bin']
  for meta in attachments:
   r=req('attachments.read',sequence=meta['sequence'],canonicalHash=meta['canonicalHash']);assert r['ok'],r
   if meta['format']=='file':assert base64.b64decode(r['data']['dataURL'].split(',',1)[1])==opaque
  again=req('attachments.queueFile',path=str(a),format='text');assert again['ok'];current=pending();assert req('attachments.removeQueued',id=current['items'][0]['id'],revision=current['revision'])['ok'];assert not pending()['items']
  assert req('attachments.queueFile',path=str(a),format='text')['ok'];assert l.dc_delete_chat(h,b'chat')
  with sqlite3.connect(data/'conversations.sqlite') as db:
   assert db.execute("SELECT count(*) FROM chat_attachment_queue WHERE chat='chat'").fetchone()[0]==0
   assert db.execute('SELECT count(*) FROM attachment_resources').fetchone()[0]==0,'Delete left queued resources'
 finally:l.dc_close(h)
server.shutdown();server.server_close()
print('PASS actual C multi-file queue keeps order/data through restart; exact revision and model image checks; bind failure atomically rolls back; all text/image sources reach one model turn; per-file history/read/remove and chat deletion GC; no absolute-path substitution')
