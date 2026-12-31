"""真实 macOS Command 的交互排版回归。只用本地配置和斜杠命令，不提交模型请求。"""
import fcntl
import json
import os
from pathlib import Path
import pty
import re
import select
import struct
import subprocess
import sys
import tempfile
import termios
import time
import unicodedata

SGR = re.compile(r"\033\[[0-9;]*m")


def cells(line):
    return sum(0 if unicodedata.combining(c) else
               2 if unicodedata.east_asian_width(c) in ("F", "W") else 1 for c in line)


def interaction(binary, root, settings, width, term, mono, plain, language="en-US"):
    env = dict(os.environ, HOME=str(root), CFFIXED_USER_HOME=str(root), LC_ALL="en_US.UTF-8")
    for name in ("TERM", "NO_COLOR", "COLUMNS"):
        env.pop(name, None)
    if term:
        env["TERM"] = term
    if mono:
        env["NO_COLOR"] = "1"
    env["DUNLIN_LANGUAGE"] = language
    master, slave = pty.openpty()
    try:
        fcntl.ioctl(slave, termios.TIOCSWINSZ, struct.pack("HHHH", 24, width, 0, 0))
        before = termios.tcgetattr(slave)
        with subprocess.Popen([binary, "--config", settings, "chat"], env=env, cwd=root,
                              stdin=slave, stdout=slave, stderr=slave, start_new_session=True) as proc:
            def read(command=None):
                if command:
                    os.write(master, command + b"\n")
                result = bytearray()
                deadline = time.monotonic() + 12
                # 帮助本身可以出现尖括号。只认独占一行的真实提示符。
                while not result.endswith(b"\n> "):
                    assert time.monotonic() < deadline and proc.poll() is None, (command, result[-100:])
                    if select.select([master], [], [], .15)[0]:
                        result.extend(os.read(master, 65536))
                return result.decode().replace("\r\n", "\n")[:-2]

            try:
                header = read()
                model = read(b"/model status")
                files = read(b"/files")
                help_text = read(b"/help")
                os.write(master, b"/q\n")
                deadline = time.monotonic() + 8
                while proc.poll() is None and time.monotonic() < deadline:
                    if select.select([master], [], [], .1)[0]:
                        os.read(master, 65536)
                assert proc.poll() == 0
            finally:
                if proc.poll() is None:
                    proc.kill()
                    proc.wait(timeout=5)
        assert termios.tcgetattr(slave) == before
    finally:
        os.close(master)
        os.close(slave)

    prefix = {"zh-Hans": "模型：", "zh-Hant": "模型：", "es": "Modelo: "}.get(language, "Model: ")
    assert prefix + "default" in model, (language, model)
    assert "本地记录.md" in files and r"\x1b[31m" in files
    assert "\u202e" not in header + files and "\033[31m" not in header + files
    assert r"\u202e" in "".join(header.split()) and r"\u202e" in "".join(files.split())
    assert bool(SGR.search(help_text)) == (term == "xterm-256color" and not mono)
    if term in ("", "dumb") or mono:
        assert not SGR.search(header + model + files)
    displayed = SGR.sub("", help_text).split("\n", 1)[1]
    assert "".join(displayed.split()) == "".join(plain.split())
    for line in SGR.sub("", header + displayed).splitlines():
        assert "\033" not in line and cells(line) <= width, (width, line)
    for line in help_text.splitlines():
        if SGR.search(line):
            assert line.endswith("\033[0m")
    print("PASS", language, term or "unset", "NO_COLOR" if mono else "", width, "columns")


def run(binary, language="en-US"):
    with tempfile.TemporaryDirectory(prefix="dunlin-mac-tty-") as directory:
        root = Path(directory)
        work = root / "中文路径-测试\u202e"
        work.mkdir()
        (work / "\033[31m本地记录.md").write_text("本地验收")
        (root / "sessions").mkdir(mode=0o700)
        settings = root / "config.json"
        settings.write_text(json.dumps(dict(model="offline", session_dir=str(root / "sessions"),
                                            base_url="http://127.0.0.1:9/v1", workspace=str(work))))
        settings.chmod(0o600)
        env = dict(os.environ, HOME=directory, CFFIXED_USER_HOME=directory, DUNLIN_LANGUAGE=language)
        plain = json.loads(subprocess.check_output([binary, "--json", "help"], env=env))["help"]
        assert "\033" not in plain and subprocess.check_output([binary, "--help"], env=env).decode() == plain + "\n"
        for width, term, mono in [(20, "", False), (32, "dumb", False), (40, "xterm-256color", False),
                                  (48, "xterm-256color", True), (80, "xterm-256color", False)]:
            interaction(binary, root, settings, width, term, mono, plain, language)


if __name__ == "__main__":
    if not __debug__ or len(sys.argv) != 2 or sys.platform != "darwin":
        raise SystemExit("请在 macOS 上提供本次构建的 Command 可执行文件路径，并开启断言")
    run(Path(sys.argv[1]).resolve(strict=True))
