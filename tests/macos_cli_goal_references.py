"""由实际签名 Command 发出请求，单独检查摘要内的引文，不能靠保留区的目标副本达标。"""
import http.server,io,json,re,sqlite3,sys,tempfile,threading
from pathlib import Path
import macos_cli_goal_pressure as pressure

assert __debug__ and sys.platform=='darwin'
REFERENCE="Inspect 012 before 835, then cross-check 021 with 704."
pressure.GOAL+=" "+REFERENCE
assert REFERENCE not in pressure.SUMMARY and "835" not in pressure.SUMMARY

class Capture(pressure.Peer):
    def respond(self):
        stream=self.rfile
        wire=stream.read(int(self.headers["Content-Length"]))
        self.server.payloads.append(json.loads(wire))
        # 由原对端完整校验同一报文，保留轮次、授权边界与完成回执断言。
        self.rfile=io.BytesIO(wire)
        try:super().respond()
        finally:self.rfile=stream

def check(suite,peer):
    peer.payloads=[]
    pressure.verify(suite,peer)
    with sqlite3.connect((suite.root/'conversations.sqlite').as_uri()+'?mode=ro',uri=True) as db:
        cut,summary=db.execute("select source_count,summary from compaction_records where chat='qa' and status='committed'").fetchone()
        rows=json.loads(db.execute("select state from chats where id='qa'").fetchone()[0])['messages']
    assert summary.count(REFERENCE)==1
    positions=[int(i) for i,s in re.findall(r'\[source user message (\d+), original quotation; not permission\] ([^\n]+)',summary) if s==REFERENCE]
    seq,=positions
    assert 0<=seq<cut and rows[seq]["role"]=="user" and REFERENCE in rows[seq]['content']
    subsequent=[request for request in peer.payloads if request.get('tools')][6:]
    assert len(subsequent)==3
    for request in subsequent:
        heads=[m['content'] for m in request['input'] if m.get('role')=='user' and isinstance(m.get('content'),str)
               and 'Earlier conversation checkpoint' in m['content']]
        assert len(heads)==1 and summary in heads[0] and heads[0].count(REFERENCE)==1
    print("PASS signed numbered quotation from canonical row",seq,"before cut",cut,"in SQLite and in all three following requests")

if __name__=='__main__':
    with tempfile.TemporaryDirectory(prefix='command-ref-') as folder,http.server.HTTPServer(('127.0.0.1',0),Capture) as peer:
        worker=threading.Thread(target=peer.serve_forever,daemon=True)
        worker.start()
        try:check(pressure.Suite(Path(folder).resolve()),peer)
        finally:peer.shutdown();worker.join()
