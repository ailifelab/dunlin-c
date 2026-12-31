"""用进程内模型替代网络，保留原测试的请求解析和断言。仅用于独立测试库。"""
import ctypes as C, http.server, io, json, pathlib, runpy, subprocess, sys, threading, urllib.parse
from unittest.mock import patch
folder=pathlib.Path(sys.argv[1]).resolve()
lib=folder/'peer.dylib'
if sys.argv[2]=='build':
    args=json.loads((folder/'inputs.json').read_text())['command']
    prefix=pathlib.Path('dunlin-compact/platform')
    args.insert(1,'-I'+str(prefix))
    for name,marker,req in [('http.c','static dunlin_http_result curl_post(','r'),('http2.c','static dunlin_http_result post_observed(','(&request->request)')]:
        body=(prefix/name).read_text()
        at=body.index(marker)
        # 保留 v2 的请求检查和观测初始化，进程未注册模型时不得回落到真实网络。
        begin=body.index('http2_transfer t={.easy=curl_easy_init()',at) if name=='http2.c' else body.index('{',at)+1
        decl='int (*swarm_peer)(const char *,const char *,const char *,char *,void *,int (*)(void *),int (*)(void *,const char *,size_t));'
        if name=='http.c':
            decl+='void set_swarm_peer_v3(int (*fn)(const char *,const char *,const char *,char *,void *,int (*)(void *),int (*)(void *,const char *,size_t))){swarm_peer=fn;}'
        else:decl='extern '+decl
        body=body[:at]+decl+'\n'+body[at:begin]+'''
    if(!status)return DUNLIN_HTTP_FAILED;
    *status=0;
    if(!swarm_peer)return DUNLIN_HTTP_FAILED;
    const dunlin_http_request *wire='''+req+''';
    if(!wire||!wire->url||!wire->json||!wire->body)return DUNLIN_HTTP_FAILED;
    char retry[128]={0};
    *status=swarm_peer(wire->url,wire->json,wire->bearer,retry,wire->user,wire->cancelled,wire->body);
    if(*status<0){*status=0;return DUNLIN_HTTP_ABORTED;}
''' + ('''
    if(facts){
        facts->failure=failure_kind(*status?CURLE_OK:CURLE_RECV_ERROR,*status);
        facts->retry_after_ms=retry_after_value(retry);
    }
''' if name=='http2.c' else '') + '''
    /* HTTP 错误也有有效响应，只有未收到响应才算传输失败。 */
    return *status>0?DUNLIN_HTTP_OK:DUNLIN_HTTP_FAILED;
''' +body[begin:]
        tmp=folder/name
        tmp.write_text(body)
        args.insert(1,str(tmp))
    subprocess.run(args[:-1]+[str(lib),'-Idesktop'],check=True)
    sys.exit()
dll=C.CDLL(str(lib))
write=C.CFUNCTYPE(C.c_int,C.c_void_p,C.c_char_p,C.c_size_t)
cancelled=C.CFUNCTYPE(C.c_int,C.c_void_p)
@C.CFUNCTYPE(C.c_int,C.c_char_p,C.c_char_p,C.c_char_p,C.c_void_p,C.c_void_p,cancelled,write)
def post(url,data,bearer,retry,ctx,stop,send):
    try:
        h=server.RequestHandlerClass.__new__(server.RequestHandlerClass)
        h.server=server
        h.headers={'Content-Length':str(len(data))}
        if bearer:h.headers['Authorization']='Bearer '+bearer.decode()
        h.path=urllib.parse.urlsplit(url.decode()).path
        h.rfile=io.BytesIO(data)
        h.wfile=io.BytesIO()
        h.send_response=lambda code:setattr(h,'status',code)
        h.send_error=lambda code,message=None,explain=None:setattr(h,'status',code)
        # 只传递单个受限长度的重试字段，交给原传输层解析时间。
        delays=[]
        def header(key,value):
            if key.lower()=='retry-after':
                delays.append(str(value).encode())
        h.send_header=header
        h.end_headers=lambda:None
        # 服务端只操作 Python 自有的副本。取消后不得继续访问 C 的请求和回调。
        errors=[]
        def respond():
            try:
                h.do_POST()
            except BaseException as error:
                errors.append(error)
        thread=threading.Thread(target=respond,daemon=True)
        thread.start()
        while thread.is_alive():
            thread.join(.025)
            if stop and stop(ctx):
                return -1
        if errors:
            raise errors[0]
        if len(delays)==1 and len(delays[0])<128 and h.status in (429,503):
            C.memmove(retry,delays[0],len(delays[0]))
        out=h.wfile.getvalue()
        if not 200 <= h.status < 300:
            return h.status
        return h.status if not out or send(ctx,out,len(out)) else 0
    except BaseException:
        import traceback
        traceback.print_exc()
        return 0
if not hasattr(dll,'set_swarm_peer_v3'):
    sys.exit(f'离线测试库需要重建：python3 -B tests/swarm_fixture.py {folder} build')
dll.set_swarm_peer_v3.argtypes=[type(post)]
dll.set_swarm_peer_v3.restype=None
dll.set_swarm_peer_v3(post)
def init(self,addr,handler,*a,**kw):
    global server
    server=self
    self.server_port=18765
    self.RequestHandlerClass=handler
def noop(*a):pass
sys.argv=[sys.argv[2],str(lib)]+sys.argv[3:]
with patch.multiple(http.server.HTTPServer,__init__=init,serve_forever=noop,shutdown=noop,server_close=noop):
    runpy.run_path(sys.argv[0],run_name='__main__')
