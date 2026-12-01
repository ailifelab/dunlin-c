#!/usr/bin/env python3
"""Real libcurl TLS/socket seams; test-only certificates, no verification bypass."""
import json,pathlib,socket,ssl,subprocess,sys,tempfile,threading,time
binary=str(pathlib.Path(sys.argv[1]).resolve())
with tempfile.TemporaryDirectory(prefix='dunlin-owned-tls-') as tmp:
    root=pathlib.Path(tmp)
    for name in ['trusted','other']:
        subprocess.run(['openssl','req','-x509','-newkey','rsa:2048','-nodes','-days','1','-subj','/CN=localhost','-addext','subjectAltName=IP:127.0.0.1,DNS:localhost','-keyout',str(root/(name+'.key')),'-out',str(root/(name+'.crt'))],check=True,stdout=subprocess.DEVNULL,stderr=subprocess.DEVNULL)
    context=ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER);context.load_cert_chain(str(root/'trusted.crt'),str(root/'trusted.key'))
    for mode in ['handshake-close','handshake-then-certificate','certificate','post-upload-close','timeout']:
        untrusted=mode in ('certificate','handshake-then-certificate')
        listener=socket.socket();listener.bind(('127.0.0.1',0));listener.listen(4);listener.settimeout(.2);port=listener.getsockname()[1];stop=threading.Event();accepts=[];requests=[];errors=[]
        def serve():
            while not stop.is_set():
                try: raw,_=listener.accept()
                except socket.timeout: continue
                except OSError: return
                accepts.append(1);raw.settimeout(2)
                if mode.startswith('handshake-') and len(accepts)==1: raw.close();continue
                if mode=='timeout': time.sleep(.6);raw.close();continue
                try:
                    with context.wrap_socket(raw,server_side=True) as conn:
                        data=b''
                        while b'\r\n\r\n' not in data: data+=conn.recv(4096)
                        headers,body=data.split(b'\r\n\r\n',1);size=int(next(h.split(b':',1)[1] for h in headers.split(b'\r\n') if h.lower().startswith(b'content-length:')))
                        while len(body)<size: body+=conn.recv(4096)
                        requests.append(body)
                        if mode!='post-upload-close': conn.sendall(b'HTTP/1.1 200 OK\r\nContent-Length: 2\r\nConnection: close\r\n\r\nok')
                except ssl.SSLError:
                    if not untrusted: errors.append('unexpected TLS failure')
                except OSError as e: errors.append(type(e).__name__)
                finally: raw.close()
        thread=threading.Thread(target=serve,daemon=True);thread.start()
        try:
            output=subprocess.check_output([binary,'https://127.0.0.1:%d/'%port,str(root/('other.crt' if untrusted else 'trusted.crt')),'200' if mode=='timeout' else '2000'],text=True,timeout=5);result=json.loads(output)
            if mode=='handshake-close':
                # The first connection closes before presenting a certificate.
                # The second must complete regular verification and send once.
                assert result['curl']==0 and result['first']==35 and result['attempts']==2 and len(accepts)==2 and requests==[b'fixture=owned'],(mode,result,accepts,requests)
            elif mode=='certificate': assert result['curl']==60 and result['attempts']==1 and not requests and result['verify']!=0,(mode,result)
            elif mode=='handshake-then-certificate': assert result['curl']==60 and result['first']==35 and result['attempts']==2 and len(accepts)==2 and not requests and result['verify']!=0,(mode,result)
            elif mode=='post-upload-close': assert result['curl']!=0 and result['attempts']==1 and requests==[b'fixture=owned'] and result['upload']>0,(mode,result)
            else: assert result['curl']==28 and result['attempts']==1 and result['elapsed']<600,(mode,result)
            assert not errors,errors;print('PASS real libcurl',mode,json.dumps(result),flush=True)
        finally: stop.set();listener.close();thread.join(3)
    # A nonexistent task-owned Unix socket yields an actual connect error
    # without depending on a host firewall's TCP reject/drop configuration.
    result=json.loads(subprocess.check_output([binary,'https://127.0.0.1/',str(root/'trusted.crt'),'1000','nonexistent.sock'],cwd=root,text=True,timeout=3))
    assert result['curl']==7 and result['attempts']==2 and result['request']==0 and result['upload']==0 and result['elapsed']<=1000,result
    print('PASS real libcurl bounded zero-byte connection recovery',json.dumps(result),flush=True)
