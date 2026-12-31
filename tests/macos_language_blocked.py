"""仅在独立的 macOS 测试进程中验证工具不可用的报告。不得替代带签名助手的写入验收。"""
import http.server
import io
import json
import os
from pathlib import Path
import re
import sys
import tempfile
import threading

from cli_desktop_dialog import Peer, terminal
from cli_desktop_saved_permissions import prepare_chats


class MissingTool(Peer):
    def do_POST(self):
        raw = self.rfile.read(int(self.headers["Content-Length"]))
        body = json.loads(raw)
        # 只读别名仍使用 shell 入口。以同一可执行文件的宿主核验结果判定写入是否可用。
        tools = {t["function"]["name"] for t in body.get("tools", [])}
        assert self.server.host_verified and "shell" in tools and not self.headers.get("Authorization")
        self.server.requests.append(body["messages"][-1]["role"])
        self.rfile = io.BytesIO(raw)
        super().do_POST()


def check(base, server, language, prefix, title):
    root, work, _, call = prepare_chats(base, server)
    host = call("command-environment-status")
    print("HOST", host)
    assert host == dict(identity="local", backend="unavailable",
                        local=dict(available=False, reason="unsupported_host"))
    server.host_verified = True
    prompt = ("\n" + prefix + "> ").encode()
    server.requests.clear()
    with terminal(root, "--lang", language, "chat", "agent") as (proc, read):
        assert b"/quit" in read(prompt)
        output = read(prompt, text="write foreground.txt").decode().replace("\r\n", "\n")
        print(language, output.split("Dunlin> ", 1)[-1].strip())
        assert "Dunlin> " + title in output and not (work / "foreground.txt").exists(), output
        pack = Path(__file__).resolve().parents[1] / "catalogs/languages" / (language + ".json")
        text = json.loads(pack.read_text())["messages"]
        lines = [text["feedback.summary_overall"].format(text["feedback.summary_incomplete"]),
                 text["feedback.summary_changes"].format(0, 0),
                 text["feedback.summary_blocked"].format(0, 0, 1, text["feedback.summary_tool"]),
                 text["feedback.summary_check_changes"]]
        expected = "Dunlin> " + "\n    ".join(lines)
        assert expected in output and (language.startswith("zh") or not re.search("[一-鿿]", output))
        seen = list(server.requests)
        assert seen.count("user") == 1 and set(seen) <= {"user", "tool"}
        assert expected in read(prompt, text="/last").decode().replace("\r\n", "\n")
        assert server.requests == seen
    assert proc.returncode == 0 and not (work / "foreground.txt").exists()
    assert call("permissions", "agent")["mode"] == "agent"
    print("PASS", language, "unavailable tool, four report lines, /last, no changes or replay")


if __name__ == "__main__":
    assert __debug__ and sys.platform == "darwin"
    os.environ.update(TERM="dumb", NO_COLOR="1")
    with tempfile.TemporaryDirectory(prefix="dl-blocked-") as temp:
        with http.server.ThreadingHTTPServer(("127.0.0.1", 0), MissingTool) as server:
            server.calls, server.requests = [], []
            threading.Thread(target=server.serve_forever, daemon=True).start()
            try:
                for locale, marker, heading in [("en", "You", "Status · Task incomplete."),
                                                ("zh-Hans", "你", "整体状态　任务未完成。"),
                                                ("zh-Hant", "你", "整體狀態　工作未完成。"),
                                                ("es", "Tú", "Estado · Tarea incompleta.")]:
                    base = Path(temp).resolve() / locale
                    base.mkdir()
                    check(base, server, locale, marker, heading)
            finally:
                server.shutdown()
