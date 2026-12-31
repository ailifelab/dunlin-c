"""纯本机协议夹具。只在插入测试中请求内建只读列表，不提供审批回调。"""
from http.server import BaseHTTPRequestHandler
import json, time, hashlib
class Peer(BaseHTTPRequestHandler):
    def log_message(self,*args):pass
    def do_POST(self):
        server=self.server
        assert self.path=="/v1/chat/completions"
        assert not self.headers.get('Authorization') and not self.headers.get("x-api-key")
        raw=self.rfile.read(int(self.headers["Content-Length"]))
        row=json.loads(raw)
        server.calls.append(row)
        index=len(server.calls)
        users=[m['content'] for m in row['messages'] if m['role']=='user']
        print("MODEL",server.case,index,hashlib.sha256(raw).hexdigest(),"users",str(users)[:400],flush=True)
        message={"role":"assistant","content":"DONE_"+str(index)}
        reason="stop"
        if index==1 and server.case in ("live","mode","freeze","pending"):
            server.before()
            (server.home/"held").touch()
            for _ in range(500):
                if (server.home/"release").exists():break
                time.sleep(.05)
            else: self.send_error(408);return
            if server.case in ("live","mode"):
                assert "job_list" in [t["function"]["name"] for t in row["tools"]]
                message={"role":"assistant","tool_calls":[{"index":0,"id":"checklist","type":"function","function":{"name":"job_list","arguments":"{}"}}]}
                reason="tool_calls"
        if server.case in ("plans","manual"):
            if index != 1:
                print("Unexpected second request", [m.get("content","")[:320] for m in row["messages"]
                                                    if m.get("role")=="tool"], flush=True)
            assert index==1
            names = [t["function"]["name"] for t in row["tools"]]
            if server.profile == "dsh-rc3":
                assert "write_file" in names
                name = "write_file"
                args=dict(path="forbidden.txt",text="NO",expected_sha256="new")
            else:
                # 默认工作区从命令入口写入。不得通过重新暴露文件工具满足旧测试。
                assert server.profile == "default" and "shell" in names and "write_file" not in names
                name = "shell"
                args = dict(command="printf NO > forbidden.txt")
            message=dict(role="assistant",content=None,tool_calls=[dict(id="check",type="function",
                function=dict(name=name,arguments=json.dumps(args)))])
            if row.get("stream"):
                # 正式 Command 使用流式协议，增量中的工具编号由协议逐条指定。
                message["tool_calls"][0]["index"]=0
            reason="tool_calls"
        def frame(delta,stop=None):
            return b"data: "+json.dumps(dict(choices=[dict(index=0,delta=delta,finish_reason=stop)])).encode()+b"\n\n"
        out=frame(message)+frame({},reason)+b"data: [DONE]\n\n"
        if not row.get("stream"):
            out=json.dumps(dict(choices=[dict(index=0,message=message,finish_reason=reason)])).encode()
        self.send_response(200)
        self.send_header("Content-Type","text/event-stream" if row.get("stream") else "application/json")
        self.send_header("Content-Length",str(len(out)))
        self.end_headers()
        self.wfile.write(out)
