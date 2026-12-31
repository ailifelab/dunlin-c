"""在原包 C 入口复现等待进度写入，单独验证真实绑定变化和未知窗口短工具链。"""
import http.server
import json
import sys
import tempfile
import threading
import time
from pathlib import Path
from desktop_context_recent_turns import CHAT, Desktop, checkpoint, connect, encoded

class Transport(http.server.BaseHTTPRequestHandler):
    def log_message(self,*args): pass
    def do_POST(self):
        assert not self.headers.get("Authorization")
        rows=json.loads(self.rfile.read(int(self.headers["Content-Length"])))["messages"]
        s=self.server
        reply=dict(role="assistant",content="ok")
        if rows[-1]["content"].startswith("DUNLIN_CONTEXT_CHECKPOINT_V1:"):
            s.summaries+=1
            if s.case=="source":
                with connect(s.db) as db:
                    newer=checkpoint(db)
                    newer["messages"][0]["content"]="newer source"
                    db.execute("UPDATE chats SET state=? WHERE id='chat'",(json.dumps(newer),))
            if s.case in ("slow","source") and s.summaries==1:
                time.sleep(11.2)
                with connect(s.db) as db:
                    s.progress=checkpoint(db).get("model_progress")
                    print("progress in durable state",s.progress,flush=True)
            if s.case=="binding":
                with connect(s.db) as db:
                    db.execute("UPDATE chat_workspace_bindings SET revision=revision+1 WHERE chat='chat'")
            reply["content"]='{"facts":[]}'
        elif s.case=="short" and s.reads<2:
            s.reads+=1
            batch=[1] if s.reads==1 else range(2,8)
            reply.update(content=None,tool_calls=[dict(id="r"+str(i),type="function",
                function=dict(name="read_file",arguments=json.dumps(dict(path=str(i)+".txt")))) for i in batch])
        else:
            s.answers+=1
        body=encoded(dict(choices=[dict(message=reply,finish_reason="tool_calls" if "tool_calls" in reply else "stop")]))
        self.send_response(200)
        self.send_header("Content-Length",str(len(body)))
        self.end_headers()
        self.wfile.write(body)

def exercise(case):
    with tempfile.TemporaryDirectory() as tmp,http.server.HTTPServer(("127.0.0.1",0),Transport) as s:
        state=Path(tmp)
        work=state/"work"
        work.mkdir()
        s.case=case
        s.db=state/"conversations.sqlite"
        s.reads=s.answers=s.summaries=0
        for i in range(1,8): (work/f"{i}.txt").write_text("s" if i==1 else str(i)*13000)
        threading.Thread(target=s.serve_forever,daemon=True).start()
        short=case=="short"
        config=dict(base_url=f"http://127.0.0.1:{s.server_port}/v1",model="fixture",protocol="chat",stream=False,
            desktop_tools="readOnly" if short else "noTools",max_tokens=0,max_context_bytes=4194304,max_message_bytes=1048576,
            desktop_context=dict(modelLimit=0,deploymentLimit=0,selectedLimit=0,outputLimit=0,requestedOutput=0,reserve=512,
                strategy="semantic",automatic=True,threshold=.25 if short else .8,retainTurns=2,summaryOutput=1024,localTriggerOnly=True))
        with Desktop(sys.argv[1],state) as app:
            assert app.lib.dc_add_chat(app.store,CHAT,CHAT,bytes(work))
            if not short:
                for i in range(3): app.send("early evidence "*4200+str(i),config)
            try:
                app.send("read files" if short else "Keep this turn"*3000,config)
            except AssertionError as failure:
                if case not in ("source","binding") or "聊天来源或工作区绑定已变化" not in str(failure): raise
            else:
                assert case not in ("source","binding")
            print(case,"summary",s.summaries,"answers",s.answers,"reads",s.reads)
            with connect(s.db) as db:
                saved=checkpoint(db)
                if short:
                    assert s.reads==2 and s.answers==1 and not s.summaries
                    assert [m["tool_call_id"] for m in saved["messages"] if m["role"]=="tool"]==["r"+str(i) for i in range(1,8)]
                elif case=="slow":
                    assert s.summaries==1 and s.answers==4 and not saved["active"] and s.progress is None
                else:
                    assert s.summaries==1 and s.answers==3
                    if case=="source": assert saved["messages"][0]["content"]=="newer source"
        s.shutdown()
        print("PASS",case)
for case in sys.argv[2:]: exercise(case)
