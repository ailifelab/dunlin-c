"""The deletion guard follows actual scheduled execution, including a cold interruption."""
from contextlib import closing
import ctypes as C
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
import json
import os
from pathlib import Path
import sqlite3
import subprocess
import sys
from tempfile import TemporaryDirectory
from threading import Event, Thread

from desktop_schedule_delivery import crash, tick
from desktop_skill_draft_management import SDK, wire


class HeldPeer(BaseHTTPRequestHandler):
    def log_message(self, *_):
        pass

    def do_POST(self):
        self.rfile.read(int(self.headers["Content-Length"]))
        self.server.calls += 1
        self.server.entered.set()
        assert self.server.release.wait(12)
        self.send_error(401)


def main():
    sdk_path = Path(sys.argv[1]).resolve()
    if len(sys.argv) > 2:
        assert sys.argv[2] == "--crash"
        crash(sdk_path, Path(sys.argv[3]), json.loads(sys.argv[4]), int(sys.argv[5]))
        return

    sdk = SDK(sdk_path)
    sdk.lib.dc_open_agent_worker.argtypes = [C.c_void_p]
    sdk.lib.dc_open_agent_worker.restype = C.c_void_p
    with TemporaryDirectory(prefix="owned-stopped-schedule-") as temporary, \
            ThreadingHTTPServer(("127.0.0.1", 0), HeldPeer) as peer:
        root = Path(temporary)
        state, work = root / "state", root / "workspace"
        state.mkdir(mode=0o700)
        work.mkdir(mode=0o700)
        marker = work / "retained.txt"
        marker.write_text("Owned workspace file")
        configuration = dict(base_url=f"http://127.0.0.1:{peer.server_port}/v1",
                             model="owned", protocol="chat", stream=False,
                             desktop_tools="ask", desktop_profile_id="owned", desktop_auth="none")
        peer.entered, peer.release, peer.calls = Event(), Event(), 0
        peer_thread = Thread(target=peer.serve_forever, daemon=True)
        peer_thread.start()
        owner = sdk.lib.dc_open(os.fsencode(state))
        assert owner
        try:
            model = dict(id="owned", name="Owned", model="owned", protocolName="chat", maxOutput=512,
                         endpoint=configuration["base_url"], authentication="none")
            sdk.get(owner, "config.save", models=[model], providers=[], revision=0)
            times = {}
            for chat in ["held", "crash", "unrelated"]:
                assert sdk.lib.dc_add_chat(owner, chat.encode(), chat.encode(), os.fsencode(work))
                sdk.get(owner, "chats.update", id=chat, field="model", value="owned")
                if chat != "unrelated":
                    schedule = sdk.get(owner, "schedule.create", chat=chat, title="Owned test schedule",
                                       prompt="Owned scheduled input", timing=dict(kind="every", seconds=60))
                    times[chat] = schedule["targetMs"]

            worker = sdk.lib.dc_open_agent_worker(owner)
            assert worker
            outcome = []
            running = Thread(target=lambda: outcome.append(tick(sdk, worker, "held", configuration, times["held"])))
            running.start()
            try:
                assert peer.entered.wait(6), "scheduled request did not enter the real HTTP peer"
                assert not sdk.lib.dc_delete_chat(owner, b"held"), "live scheduled chat was deleted"
            finally:
                peer.release.set()
                running.join(14)
                assert not running.is_alive()
                sdk.lib.dc_close(worker)
            assert outcome[0]["status"] == "failed", outcome[0]
            assert sdk.lib.dc_delete_chat(owner, b"held"), "failed scheduled chat refused explicit deletion"
            sdk.lib.dc_close(owner)
            owner = None
            died = subprocess.run([sys.executable, "-B", __file__, str(sdk_path), "--crash", str(state),
                                    wire(configuration).decode(), str(times["crash"])], timeout=20)
            assert died.returncode == 73
            owner = sdk.lib.dc_open(os.fsencode(state))
            assert owner
            recovery = sdk.get(owner, "recovery.inspect", chat="crash")
            assert recovery["active"]
            assert sdk.lib.dc_delete_chat(owner, b"crash"), "stopped scheduled chat kept by a recoverable checkpoint"
            with closing(sqlite3.connect((state / "conversations.sqlite").as_uri() + "?mode=ro", uri=True)) as db:
                assert db.execute("SELECT id FROM chats").fetchall() == [("unrelated",)]
                assert db.execute("SELECT count(*) FROM session_schedules").fetchone() == (0,)
                assert db.execute("SELECT count(*) FROM session_schedule_receipts").fetchone() == (0,)
            assert peer.calls == 1 and marker.read_text() == "Owned workspace file"
            print("PASS live deletion blocked; a failed and a cold interrupted scheduled chat removed without replay")
        finally:
            if owner:
                sdk.lib.dc_close(owner)
            peer.shutdown()
            peer_thread.join()


if __name__ == "__main__":
    main()
