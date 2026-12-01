#!/usr/bin/env python3
"""Run the native chat/project driver against a disposable loopback model."""
import http.server
import hashlib
import sqlite3
import json
import os
import pathlib
import subprocess
import sys
import tempfile
import time
import threading

class Peer(http.server.BaseHTTPRequestHandler):
    def log_message(self, *_):
        pass

    def add_receipt(self, chat):
        work, state = self.server.work, self.server.state
        before, after = "restored original", "current revision"
        filename = "receipt-fixture.txt"
        (work / filename).write_text(after)
        stat = work.stat()
        hash_text = lambda text: hashlib.sha256(text.encode()).hexdigest()
        with sqlite3.connect(str(state / "conversations.sqlite")) as db:
            db.create_function("unixepoch", 0, lambda: int(time.time()))
            for value in (before, after):
                db.execute("INSERT INTO file_history_blobs(hash,text,bytes) VALUES(?,?,?)",
                           (hash_text(value), value, len(value)))
            db.execute("""INSERT INTO file_operations
                    (id,chat,run,call_id,proposal,grant_id,project,root,device,inode,path,operation,before_hash,after_hash,
                     existed,after_exists,args_hash,state)
                    VALUES(?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?)""",
                       ("f" * 64,chat,"historical-run","historical-call",0,0,"p",str(work),str(stat.st_dev),
                        str(stat.st_ino),filename,"write_file",hash_text(before),hash_text(after),1,1,"0" * 64,"applied"))
    def do_POST(self):
        body = json.loads(self.rfile.read(int(self.headers["Content-Length"])))
        if self.path == '/v1/seed-unknown':
            # Test-only external SQL peer, after all model workers have ended.
            # The last canonical assistant tool call is filtered from the public
            # message DTO, so its outcome must still render after that prefix.
            chat=body['chat']
            state=dict(messages=[dict(role='user',content='Owned unknown fixture'),dict(role='assistant',content=None,tool_calls=[dict(id='unconfirmed',type='function',function=dict(name='write_file',arguments='{"path":"never-executed","text":"x"}'))])],active=True,status=5,pending=dict(id='unconfirmed'),_dunlin_run='owned-render-unknown')
            with sqlite3.connect(str(self.server.state/'conversations.sqlite')) as db:
                db.create_function('unixepoch',0,lambda:int(time.time()))
                db.create_function('dunlin_attachment_writer_v1',0,lambda:1)
                db.create_function('dunlin_workspace_writer_v1',0,lambda:1)
                db.execute('UPDATE chats SET state=? WHERE id=?',(json.dumps(state),chat))
                db.execute("INSERT INTO run_records(id,chat,profile,snapshot,status) VALUES('owned-render-unknown',?,'fixture','{}','unknown')",(chat,))
            data=b'{}';self.send_response(200);self.send_header('Content-Length',str(len(data)));self.end_headers();self.wfile.write(data);return
        if self.path == "/v1/embeddings":
            assert os.environ.get("DUNLIN_UI_INBOX_KNOWLEDGE") and not self.headers.get("Authorization")
            self.server.embeddings.append(body)
            data = json.dumps(dict(object="list", model=body["model"],
                data=[dict(object="embedding", index=0, embedding=[1, 0])])).encode()
            self.send_response(200)
            self.send_header("Content-Length", str(len(data)))
            self.end_headers()
            self.wfile.write(data)
            return
        assert body["model"] == "fixture" and self.path == "/v1/chat/completions"
        assert not self.headers.get("Authorization")
        self.server.requests.append(body)
        messages = body["messages"]
        last = messages[-1]
        image = isinstance(last["content"], list)
        if image:
            parts = last["content"]
            task = next(it["text"] for it in parts if it["type"] == "text")
            url = next(it["image_url"]["url"] for it in parts if it["type"] == "image_url")
            import base64, struct
            binary = base64.b64decode(url.split(",", 1)[1])
            assert binary[:8] == b"\x89PNG\r\n\x1a\n" and struct.unpack(">II", binary[16:24]) == (4, 3)
        else:
            task = last["content"]
        self.server.seen.append((last["role"], task, body.get("tools")))
        if task == "retry-fixture" and not getattr(self.server, "failed_once", False):
            self.server.failed_once = True
            self.send_error(422, "owned fixture transport error")
            return
        message = {"role": "assistant"}
        reason = "stop"
        if isinstance(task,str) and task.partition('\n')[0] == 'gtk-auto-inbox':
            (self.server.state / 'auto-inbox-started').touch()
            deadline = time.monotonic() + 18
            while not (self.server.state / 'auto-inbox-release').exists():
                assert time.monotonic() < deadline
                time.sleep(.02)
            message['content'] = 'GTK first inbox reply'
        elif 'GTK_QUEUED_TURN' in task:
            assert any(m.get('content') == 'GTK first inbox reply' for m in messages)
            message['content'] = 'GTK automatic next reply'
        elif 'GTK_LATER_TURN' in task:
            assert any(m.get('content') == 'GTK automatic next reply' for m in messages)
            message['content'] = 'GTK automatic later reply'
        elif task == 'gtk-send-direct-wake':
            reason = 'tool_calls'
            message['content'] = None
            message['tool_calls'] = [dict(id='gtk-inbox-wake', type='function', function=dict(
                name='send_child_message', arguments=json.dumps(dict(
                    agent_id='gtk-cold-child', id='gtk-inbox-wake', message='GTK_DIRECTED_BODY'))))]
        elif 'GTK_DIRECTED_BODY' in task and '[子任务结算' not in task:
            assert any(m.get('content') == 'gtk-cold-inbox-seed' for m in messages)
            message['content'] = 'GTK directed inbox reply'
        elif (task == 'gtk-cold-inbox-seed' or last.get('tool_call_id') == 'gtk-inbox-wake' or
                (os.environ.get('DUNLIN_UI_INBOX_KNOWLEDGE') and '[子任务结算' in task)):
            message['content'] = 'GTK cold inbox fixture'
        elif task.startswith('layout-') and last['role']=='user':
            kind=task[len('layout-'):]
            if kind.startswith('stream-'):kind=kind[len('stream-'):]
            if kind in ['resize','context','settings-notice','general-controls','notification-controls']:kind='prose'
            if kind=='prose': text=('A long reply must scroll inside the conversation without moving the composer. '*14+'\n\n')*35
            elif kind=='token': text='Long unbroken output: '+('x'*12000)
            elif kind=='code': text='```text\n'+('0123456789abcdef'*160+'\n')*18+'```'
            elif kind=='table': text='| '+' | '.join('Column '+str(i) for i in range(16))+' |\n| '+' | '.join('---' for _ in range(16))+' |\n| '+' | '.join('value'*75 for _ in range(16))+' |'
            elif kind in ['reasoning','reasoning-hidden']:
                text='Public stream complete';message['reasoning_content']='PUBLIC-REASONING-731\n'+('Public displayable content only. '*30+'\n')*30
            else: raise AssertionError(kind)
            message['content']=text
        elif task=='public-reasoning-fixture':
            message['content']='Public reasoning fixture complete';message['reasoning_content']='PUBLIC-REASONING-731'
        elif image:
            assert "image-prompt" in task, task
            message["content"] = "Image received"
        elif task == "attachment-message":
            assert messages[-2]["role"] == "user"
            assert "attachment-body" in messages[-2]["content"]
            assert sum(str(m["content"]).count("attachment-body") for m in messages) == 1
            assert str(self.server.work / "attach.txt") not in json.dumps(messages)
            message["content"] = "Attachment received"
        elif "reference-data" in task and "project-reference" in task:
            assert "source-file-content" in task
            message["content"] = "Reference received"
        elif "project-reference" in task:
            raise AssertionError("selected source missing")
        elif next((m.get("content") for m in reversed(messages) if m.get("role")=="user"),None)=="progress-fixture":
            prior = json.loads(last["content"]) if last["role"]=="tool" else None
            if prior and prior.get("counts",{}).get("completed")==2:
                message["content"]="Progress fixture complete; this tests task metadata only."
            else:
                todos=[dict(content="First fixture step",status="completed" if prior else "in_progress"),dict(content="Second fixture step",status="completed" if prior else "pending")]
                message["content"]=None
                message["tool_calls"]=[dict(id="progress-final" if prior else "progress-start",type="function",function=dict(name="todo_write",arguments=json.dumps(dict(todos=todos))))]
                reason="tool_calls"
        elif task == "rich-fixture":
            message["content"] = "# Result\n- **safe** with `code`\n\n| A | B |\n| --- | --- |\n| 1 | 2 |\n\n```c\n<tag>\n```"
        elif task == "html-fixture":
            message["content"] = "<article><h1>Native HTML</h1><p><b>emphasis</b></p><script>never-load</script><img alt='safe alternative' src='http://127.0.0.1:1/no' /></article>"
        elif task == "deny-write":
            with sqlite3.connect(str(self.server.state / "conversations.sqlite")) as db:
                rows = db.execute("SELECT id FROM chats WHERE workspace=?", (str(self.server.work),)).fetchall()
            assert len(rows) == 1
            self.add_receipt(rows[0][0])
            message["content"] = None
            message["tool_calls"] = [{"id": "test-denial", "type": "function",
                "function": {"name": "write_file", "arguments": json.dumps({
                    "path": "disallowed.txt", "text": "must never be written",
                    "expected_sha256": "new"})}}]
            reason = "tool_calls"
        else:
            message["content"] = ("Permission denied and preserved" if last["role"] == "tool"
                                  else "Reply " + task.split("\n", 1)[0])
        if body.get("stream"):
            delta = dict(message)
            if "tool_calls" in delta:
                delta["tool_calls"][0]["index"] = 0
            chunk = {"choices": [{"index": 0, "delta": delta, "finish_reason": reason}]}
            data = ("data: " + json.dumps(chunk) + "\n\ndata: [DONE]\n\n").encode()
            mime = "text/event-stream"
        else:
            data = json.dumps({"choices": [{"index": 0, "message": message, "finish_reason": reason}]}).encode()
            mime = "application/json"
        if str(task).startswith('layout-stream-') and body.get('stream'):
            first=('data: '+json.dumps(dict(choices=[dict(index=0,delta=message,finish_reason=None)]))+'\n\n').encode()
            last=b'data: {"choices":[{"index":0,"delta":{},"finish_reason":"stop"}]}\n\ndata: [DONE]\n\n'
            self.send_response(200);self.send_header('Content-Type',mime);self.send_header('Content-Length',str(len(first)+len(last)));self.end_headers();self.wfile.write(first);self.wfile.flush();time.sleep(1.5);self.wfile.write(last);return
        self.send_response(200)
        self.send_header("Content-Type", mime)
        self.send_header("Content-Length", str(len(data)))
        self.end_headers()
        self.wfile.write(data)

with tempfile.TemporaryDirectory(prefix="dunlin-gtk-") as tmp:
    root = pathlib.Path(tmp)
    state, work = root / "state", root / "work"
    state.mkdir(mode=0o700)
    (work / "src").mkdir(parents=True)
    (work / "src" / "fixture.txt").write_text("source-file-content")
    (work / "attach.txt").write_text("attachment-body")
    server = http.server.HTTPServer(("127.0.0.1", 0), Peer)
    server.work, server.state = work, state
    server.seen = []
    server.requests = []
    server.embeddings = []
    thread = threading.Thread(target=server.serve_forever, daemon=True)
    thread.start()
    try:
        subprocess.run([sys.argv[1], str(state), str(work),
                        "http://127.0.0.1:{}/v1".format(server.server_port)], timeout=90, check=True)
        if os.environ.get('DUNLIN_UI_PROJECT_CONTINUATION'):
            assert len(server.requests)==2
            assert [m['content'] for m in server.requests[-1]['messages'] if m['role']=='user']==[
                'gtk-project-source','gtk-project-continuation']
            continue_checks = False
        elif os.environ.get('DUNLIN_UI_AUTO_INBOX'):
            assert len(server.seen)>=2
            assert server.seen[0][1].splitlines()[0]=='gtk-auto-inbox' and 'GTK_QUEUED_TURN' in server.seen[1][1]
            if os.environ.get('DUNLIN_UI_INBOX_KNOWLEDGE'):
                assert server.embeddings[:3] == [dict(model='gtk-inbox-embedding', input=source, encoding_format='float')
                    for source in ('gtk-auto-inbox', 'GTK_QUEUED_TURN', 'GTK_DIRECTED_BODY')], server.embeddings
                assert 'gtk-inbox-source:chunk:0' in server.seen[1][1]
                directed=[task for _,task,_ in server.seen if 'GTK_DIRECTED_BODY' in task and '[子任务结算' not in task]
                assert len(directed)==1 and 'gtk-inbox-source:chunk:0' in directed[0],directed
                print('PASS native GTK composer and worker bind queued and directed inbox inference to the addressed body')
            else:
                assert len(server.seen)==3 and 'GTK_LATER_TURN' in server.seen[2][1]
            continue_checks = False
        elif os.environ.get('DUNLIN_UI_PLAN_DRAFT'):
            assert not server.requests
            continue_checks = False
        elif os.environ.get('DUNLIN_UI_SKILL_DRAFT'):
            assert len(server.requests) == 1
            assert server.requests[0]['messages'][-1]['content'] == 'owned-skill-source'
            continue_checks = False
        elif os.environ.get('DUNLIN_UI_AGENT_TREE'):
            assert [body['messages'][-1]['content'] for body in server.requests] == ['tree-source']
            continue_checks = False
        elif os.environ.get('DUNLIN_UI_GENERAL_AGENT'):
            assert len(server.requests) == 2
            fork = server.requests[-1]
            assert not fork.get("tools")
            assert [m["content"] for m in fork["messages"] if m["role"] == "user"] == [
                "ordinary-fixture", "ordinary-branch"]
            print("PASS native GTK ordinary-chat fork projects retained history with tools disabled")
            continue_checks = False
        elif os.environ.get('DUNLIN_UI_LAYOUT_CASE'):
            print('PASS native GTK bounded window layout fixture');continue_checks=False
        else: continue_checks=True
        arrivals = [task for role, task, _ in server.seen if role == "user"]
        expected = {"ordinary-fixture", "rich-fixture", "html-fixture", "project-fixture", "deny-write", "agent-one", "agent-two"}
        assert not continue_checks or expected <= {item.split("\n", 1)[0] for item in arrivals}, arrivals
        assert not continue_checks or sum("source-file-content" in t for t in arrivals) == 1
        assert not continue_checks or any("reference-data" in t and "project-reference" in t for t in arrivals)
        assert not continue_checks or any("collaboration-example" in json.dumps(body, ensure_ascii=False) for body in server.requests
                   if str(body["messages"][-1]["content"]).startswith("agent-two"))
        # Ordinary chats use Agent Core tools, per the restored desktop Agent contract.
        assert not continue_checks or next(tools for role, task, tools in server.seen if task == "ordinary-fixture")
        assert not continue_checks or next(tools for role, task, tools in server.seen if task == "project-fixture")
        if continue_checks: print("PASS loopback transport, project tool scope, both worker transcripts")
    finally:
        server.shutdown()
        server.server_close()
        thread.join()
