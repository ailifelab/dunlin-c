"""Drive the production SwiftUI and GTK online timers against one private peer."""
import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import threading
import time
from http.server import BaseHTTPRequestHandler

from desktop_plan_review import ModelServer
from desktop_fixture_sqlite import isolated_sqlite
from desktop_skill_draft_management import SDK, wire


class Peer(BaseHTTPRequestHandler):
    def log_message(self, *_):
        pass

    def do_POST(self):
        request = json.loads(self.rfile.read(int(self.headers['Content-Length'])))
        text = [row['content'] for row in request['messages'] if row['role']=='user']
        self.server.calls.append((request['model'], text))
        if self.server.stop_file:
            self.server.stop_file.write_text('started')
            time.sleep(3)
        if request.get('stream'):
            row = dict(choices=[dict(index=0,delta=dict(role='assistant',content='Owned cold reply'),
                                     finish_reason='stop')])
            body = b'data: '+wire(row)+b'\n\ndata: [DONE]\n\n'
            mime = 'text/event-stream'
        else:
            body = wire(dict(choices=[dict(index=0,finish_reason='stop',message=dict(
                role='assistant',content='Owned cold reply'))]))
            mime = 'application/json'
        self.send_response(200)
        self.send_header('Content-Type',mime)
        self.send_header('Content-Length',str(len(body)))
        self.end_headers()
        try:
            self.wfile.write(body)
        except (BrokenPipeError, ConnectionResetError):
            assert self.server.stop_file


def exercise(platform, executable, library, stop):
    sdk = SDK(library)
    with tempfile.TemporaryDirectory(prefix='dunlin-schedule-native-') as tmp, ModelServer(('127.0.0.1',0),Peer) as peer:
        state, work = Path(tmp)/'state', Path(tmp)/'work'
        state.mkdir(mode=0o700)
        work.mkdir(mode=0o700)
        peer.calls = []
        peer.stop_file = Path(tmp)/'provider-started' if stop else None
        endpoint = 'http://127.0.0.1:{}/v1'.format(peer.server_port)
        db = sdk.lib.dc_open(os.fsencode(state))
        assert db
        try:
            profiles=[dict(id=chat+'-profile',name=chat,model=chat+'-model',protocolName='chat',
                           endpoint=endpoint,maxOutput=256,authentication='none')
                      for chat in ('visible','cold')]
            sdk.get(db,'config.save',revision=0,models=profiles,providers=[])
            for chat in ('visible','cold','a-no-profile'):
                assert sdk.lib.dc_add_chat(db,chat.encode(),chat.encode(),os.fsencode(work))
                sdk.get(db,'chats.update',id=chat,field='model',value=chat+'-profile')
            sdk.get(db,'chats.update',id='visible',field='draft',value='Keep this draft')
            for chat in ('visible','cold','a-no-profile'):
                sdk.get(db,'schedule.create',chat=chat,title='Owned '+chat+' reminder',
                        prompt='Owned '+chat+' task',timing=dict(kind='after',seconds=1))
        finally:
            sdk.lib.dc_close(db)
        server=threading.Thread(target=peer.serve_forever,daemon=True)
        server.start()
        try:
            env=dict(os.environ,DUNLIN_UI_SCHEDULE_WAKE='1')
            if stop:
                env['DUNLIN_WAKE_TEST_STOP_FILE']=str(peer.stop_file)
            if platform=='mac':
                subprocess.run([executable,'--data-dir',str(state)],env=env,check=True,timeout=30)
            else:
                assert platform=='gtk'
                subprocess.run([executable,str(state),str(work),endpoint],
                    env=env,check=True,timeout=30)
            assert peer.calls==[('cold-model',['[Scheduled reminder] Owned cold reminder\nOwned cold task'])],peer.calls
            db = sdk.lib.dc_open(os.fsencode(state))
            assert db
            try:
                messages=sdk.take(sdk.lib.dc_messages(db,b'cold'))
                assert messages[0]['source']['kind']=='schedule'
                if stop:
                    assert all(row['content']!='Owned cold reply' for row in messages),messages
                else:
                    assert messages[-1]['content']=='Owned cold reply'
                assert sdk.take(sdk.lib.dc_messages(db,b'visible'))==[]
                assert sdk.take(sdk.lib.dc_messages(db,b'a-no-profile'))==[]
                assert sdk.get(db,'chats.metadata',id='visible')['draft']=='Keep this draft'
                assert sdk.get(db,'schedule.list',chat='cold')==[]
                assert len(sdk.get(db,'schedule.list',chat='visible'))==1
                assert len(sdk.get(db,'schedule.list',chat='a-no-profile'))==1
                sql=isolated_sqlite.connect(state/'conversations.sqlite')
                try:
                    receipt=sql.execute('SELECT state FROM session_schedule_receipts WHERE session=?',('cold',)).fetchall()
                    assert receipt==[(4 if stop else 2,)],receipt
                finally:
                    sql.close()
                print('PASS exact provider trace and durable schedule source, no second send or visible-chat mutation')
            finally:
                sdk.lib.dc_close(db)
        finally:
            peer.shutdown()
            server.join()


if __name__=='__main__':
    for stop in (False,True):
        exercise(*sys.argv[1:],stop)
