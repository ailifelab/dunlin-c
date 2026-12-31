"""只在临时项目中核对 Command 的工作区确认原文，全部拒绝，检查没有写入。"""
from pathlib import Path
import json
import os
import pty
import select
import subprocess
import sys
import tempfile

from cli_desktop_workspace_plus import cli, workspace_ready, ws_invoke, ws_review

assert __debug__ and sys.platform == "darwin"
labels = {"en":"New folder", "en-US":"New folder", "en-GB":"New folder", "en-AU":"New folder", "zh-Hans":"新文件夹",
          "zh-Hant":"新資料夾", "es":"Nueva carpeta"}
with tempfile.TemporaryDirectory(prefix="workspace-language-") as home:
    os.environ.update(HOME=home, CFFIXED_USER_HOME=home, TMPDIR=home)
    base = Path(home).resolve()
    root = workspace_ready(base)
    folder = base / "Proyecto-ñ-{1}-75%"
    folder.mkdir()
    original = ws_invoke(root, "session-workspace", "second")
    errors = []
    for code, caption in labels.items():
        args = ws_review(root, "session-bind", "second", str(folder))
        master, slave = pty.openpty()
        try:
            with subprocess.Popen([cli, "--language", code, "--desktop-data", str(root), "--identity", "local",
                                   "--json", *args], cwd=base, stdin=slave, stderr=slave, stdout=subprocess.PIPE) as proc:
                display = b""
                try:
                    while b"[y/N]" not in display:
                        ready = select.select([master, proc.stdout], [], [], 10)[0]
                        assert master in ready, (proc.poll(), display[-150:])
                        display += os.read(master, 4096)
                    os.write(master, b"no\n")
                    result = proc.communicate(timeout=8)[0]
                    assert proc.returncode == 1 and json.loads(result)["status"] == "error"
                finally:
                    if proc.poll() is None:
                        proc.terminate()
        finally:
            os.close(master)
            os.close(slave)
        assert original == ws_invoke(root, "session-workspace", "second")
        text = display.decode()
        assert folder.name in text and "private-" not in text
        print(code, next(line for line in text.splitlines() if folder.name in line))
        if caption not in text or (code.split("-")[0] != "en" and "New folder:" in text):
            errors.append(code)
    assert not errors, errors
    print("PASS four languages and three legacy aliases, workspace prompts, opaque path, declined, no changes")
