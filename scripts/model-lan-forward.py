#!/usr/bin/env python3
"""TCP-only LAN access to an existing loopback model; no inference or content logs."""
import argparse,select,socket,socketserver
p=argparse.ArgumentParser();p.add_argument('--bind',required=True);p.add_argument('--port',type=int,default=1235);p.add_argument('--allow',required=True);a=p.parse_args()
class Handler(socketserver.BaseRequestHandler):
    def handle(self):
        if self.client_address[0]!=a.allow:return
        peer=None
        try:
            peer=socket.create_connection(('127.0.0.1',1234),timeout=120)
            self.request.settimeout(120);peer.settimeout(120)
            while True:
                ready,_,_=select.select([self.request,peer],[],[],120)
                if not ready:return
                for source in ready:
                    data=source.recv(65536)
                    if not data:return
                    (peer if source is self.request else self.request).sendall(data)
        except OSError:pass
        finally:
            if peer:peer.close()
class Server(socketserver.ThreadingTCPServer):
    allow_reuse_address=True;daemon_threads=True
with Server((a.bind,a.port),Handler) as server:
    print('LAN TCP forward ready; one device IP allowed; model process unchanged.',flush=True)
    server.serve_forever()
