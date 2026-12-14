"""Ephemeral loopback-only UI test route to existing local model.

Normal route forwards immediately. The explicitly named idle route forwards
one real response chunk then withholds later bytes for 125s: fault injection,
never evidence of a natural model stall. User API key stays only in memory.
"""
from pathlib import Path
import http.client,http.server,json,secrets,sys,threading,time
stage=Path(sys.argv[1]).resolve();report=Path(sys.argv[2]).resolve()
assert (stage/'OWNER').is_file()
key=json.loads((Path.home()/'.omlx/settings.json').read_text())['auth']['api_key']
cap=secrets.token_urlsafe(24);rows=[];lock=threading.Lock()
def save(row):
    with lock:
        rows.append(row);report.write_text(json.dumps(rows,ensure_ascii=False,indent=2)+'\n')
class Peer(http.server.BaseHTTPRequestHandler):
    protocol_version='HTTP/1.1'
    def log_message(self,*_):pass
    def do_GET(self):self.relay(False)
    def do_POST(self):self.relay(True)
    def relay(self,post):
        parts=self.path.split('/')
        if len(parts)<5 or parts[1]!=cap or parts[2] not in ('normal','idle'):
            self.send_error(404);return
        suffix='/'+'/'.join(parts[3:]);mode=parts[2]
        if (post and suffix!='/v1/chat/completions') or (not post and suffix!='/v1/models'):
            self.send_error(404);return
        count=int(self.headers.get('Content-Length','0'))
        if count>2097152:self.send_error(413);return
        body=self.rfile.read(count) if post else None
        request=json.loads(body) if post else None
        if post and request.get('model')!='Qwen3-14B-MLX-4bit':self.send_error(400);return
        row=dict(route=mode,method=self.command,path=suffix,request=request,started=time.monotonic(),chunks=[],faultInjected=False)
        connection=http.client.HTTPConnection('127.0.0.1',1234,timeout=180)
        try:
            connection.request(self.command,suffix,body,{'Authorization':'Bearer '+key,'Content-Type':'application/json','Accept':'text/event-stream','Connection':'close'})
            response=connection.getresponse();row['status']=response.status;row['headersSeconds']=time.monotonic()-row['started']
            self.send_response(response.status);self.send_header('Content-Type',response.getheader('Content-Type','application/json'));self.send_header('Connection','close');self.end_headers()
            first=True
            while True:
                chunk=response.read1(8192)
                if not chunk:break
                at=time.monotonic()-row['started']
                self.wfile.write(chunk);self.wfile.flush();row['chunks'].append(dict(seconds=at,bytes=len(chunk)));save(dict(row))
                if first and mode=='idle' and post and response.status==200:
                    row['faultInjected']=True;save(dict(row));time.sleep(125);break
                first=False
            row['finishedSeconds']=time.monotonic()-row['started']
        except (BrokenPipeError,ConnectionResetError):row['downstreamCancelled']=True
        except Exception as error:row['error']=type(error).__name__
        finally:connection.close();self.close_connection=True;save(row)
server=http.server.ThreadingHTTPServer(('127.0.0.1',0),Peer);server.daemon_threads=True;server.timeout=.3
(stage/'ui-route.json').write_text(json.dumps(dict(port=server.server_port,capability=cap,normal=f'http://127.0.0.1:{server.server_port}/{cap}/normal/v1',idle=f'http://127.0.0.1:{server.server_port}/{cap}/idle/v1',credentialPolicy='Existing upstream API key is memory-only; random test-route capability expires with this process.'))+'\n')
print('owned loopback UI route ready',flush=True)
try:
    while not (stage/'STOP-UI-ROUTE').exists():server.handle_request()
finally:server.server_close();key=None
