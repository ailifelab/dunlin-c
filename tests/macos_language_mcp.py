"""只检查 MCP 桥接程序的帮助和参数错误。不得连接真实服务或目录。"""
from pathlib import Path
import os
import subprocess
import sys
import tempfile

binary = Path(sys.argv[1]).resolve(strict=True)
assert __debug__ and sys.platform == "darwin"
cases = {"en":("Usage", "absolute"), "en-US":("Usage", "absolute"), "en-GB":("Usage", "absolute"), "en-AU":("Usage", "absolute"),
         "es":("Uso", "absoluta"), "zh-Hans":("用法", "绝对路径"), "zh-Hant":("用法", "絕對路徑")}
bad = []
with tempfile.TemporaryDirectory() as tmp:
    for code, (usage, absolute) in cases.items():
        for args, rc, hint in [(["--help"], 0, usage), (["--descriptor", "file"], 2, absolute)]:
            result = subprocess.run([binary, *args], capture_output=True, text=True, timeout=3, cwd=tmp,
                                    env=dict(HOME=tmp, CFFIXED_USER_HOME=tmp, DUNLIN_LANGUAGE=code))
            assert result.returncode == rc and not result.stdout
            if rc == 0:
                assert all(s in result.stderr for s in ("dunlin-mcp --descriptor", "--mcp-server", "mcp-server.json"))
            print(code, rc, result.stderr.splitlines()[0])
            if hint not in result.stderr:
                bad.append((code, args[0]))
assert not bad, bad
print("PASS four languages and three legacy aliases, stderr only, original help flags and rejection codes")
