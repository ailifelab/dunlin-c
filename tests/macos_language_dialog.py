"""用本机测试版 Command、隔离的凭据适配器与真实 PTY 验证回复语言和项目工具策略。"""
import http.server
import io
import json
import os
from pathlib import Path
import signal
import sys
import tempfile
import threading

from cli_desktop_dialog import Peer, terminal
from cli_desktop_saved_permissions import prepare_chats
from macos_acceptance_project import workspace


class Requests(Peer):
    def do_POST(self):
        payload = self.rfile.read(int(self.headers["Content-Length"]))
        assert self.headers.get("Authorization") is None
        self.server.observed.append(json.loads(payload))
        old, self.rfile = self.rfile, io.BytesIO(payload)
        try:
            super().do_POST()
        finally:
            self.rfile = old


def verify(peer, base):
    root, _, _, call = prepare_chats(base, peer)
    # 所有请求都是临时项目中的普通文本，任何一条出现审批都必须让测试失败。
    names = {**dict.fromkeys(("en", "en-US", "en-GB", "en-AU"), "English"),
             "zh-Hans": "Simplified Chinese", "zh-Hant": "Traditional Chinese", "es": "Spanish"}
    for policy in ("noTools", "ask"):
        with workspace(root) as (_, api):
            project, = api("projects.list")
            if project["policy"] != policy:
                project = api("projects.update", **dict(project, policy=policy))
            assert project["policy"] == policy
        for code, name in names.items():
            prefix = "你" if code.startswith("zh-") else "Tú" if code == "es" else "You"
            marker = ("\n" + prefix + "> ").encode()
            start = len(peer.observed)
            with terminal(root, "--language", code, "chat", "request") as (proc, read):
                assert b"/quit" in read(marker)
                # 新终端没有本进程的任务号。需指向已保存的聊天，不能重投上次请求。
                empty = read(marker, text="/last")
                assert b"/history" in empty and b"Dunlin> " not in empty, empty
                if start:
                    assert b"responded normal" in read(marker, text="/history")
                assert len(peer.observed) == start
                if code == "en-US" and policy == "noTools":
                    read(b"Ctrl-C to cancel", text="wait")
                    assert peer.started.wait(timeout=8)
                    proc.send_signal(signal.SIGINT)
                    try:
                        read(b"Cancellation requested.", timeout=6)
                    finally:
                        peer.release.set()
                    assert b"cancelled" in read(marker)
                    assert len(peer.observed) == start + 1
                    start += 1
                    print("PASS noTools cancellation retained the original task")
                answer = read(marker, text="normal")
                assert b"Dunlin> responded normal" in answer and b"terminal_review_unavailable" not in answer
                assert b"responded normal" in read(marker, text="/last")
            assert proc.returncode == 0 and len(peer.observed) == start + 1
            wire = peer.observed[start]
            assert wire["messages"][-1]["content"] == "normal"
            prompt = "\n".join(m["content"] for m in wire["messages"] if m["role"] == "system")
            assert prompt.count(f"Reply in {name} unless the user explicitly requests another language. ") == 1
            assert "Preferred reply language is Simplified Chinese" not in prompt
            if policy == "noTools":
                assert not wire.get("tools") and "No tools or filesystem access are available." in prompt
            else:
                assert wire["tools"] and "command sandbox" in prompt and "do not provide administrator elevation" in prompt
            assert call("permissions", "request")["mode"] == "request"
            print("PASS", policy, code, "one request, no replay, original policy and reply language")


if __name__ == "__main__":
    assert __debug__ and sys.platform == "darwin"
    os.environ.update(TERM="dumb", NO_COLOR="1", DUNLIN_LANGUAGE="en-US")
    with tempfile.TemporaryDirectory(prefix="dl-language-") as temp:
        with http.server.ThreadingHTTPServer(("127.0.0.1", 0), Requests) as server:
            server.calls, server.observed = [], []
            server.started, server.release = threading.Event(), threading.Event()
            threading.Thread(target=server.serve_forever, daemon=True).start()
            try:
                verify(server, Path(temp).resolve())
            finally:
                server.release.set()
                server.shutdown()
