"""编译真实拖放入口、流式游标及 NSItemProvider，独立注入界面状态。"""
import argparse
from pathlib import Path
import subprocess
from macos_language_support import SIMPLIFIED, language_bridge
import os

parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument("stage", type=Path)
args = parser.parse_args()
root = Path(__file__).resolve().parents[1]
chat = root / "dunlin-copilot/macos/Sources/DunlinApp/Chat"
stage = args.stage.resolve()
stage.mkdir(mode=0o700, parents=True, exist_ok=False)
for sub in ("home", "tmp", "modules"):
    (stage / sub).mkdir(mode=0o700)
env = dict(os.environ, HOME=str(stage / "home"), CFFIXED_USER_HOME=str(stage / "home"),
           TMPDIR=str(stage / "tmp") + "/", CLANG_MODULE_CACHE_PATH=str(stage / "modules"))
store = (chat / "AttachmentStore.swift").read_text()
entry = store[store.index("  func receiveFileDrop("):store.index("  func removeAttachment(")]
# 在原回调退出时唤醒用例，确保“未改动草稿”是在处理完迟到结果后观测的。
opening = "FileDropReader.read(providers) { result in"
assert entry.count(opening) == 1
entry = entry.replace(opening, opening + "\n      defer { self.didFinishDrop() }")
source = stage / "Entry.swift"
source.write_text("import AppKit\nextension WorkspaceStore {\n" + entry + "}\n")
binary = stage / "chat-delivery"
cmd = ["xcrun", "swiftc", *language_bridge(stage, env), "-parse-as-library", "-swift-version", "5", "-j", "1",
       "-target", "arm64-apple-macos26.0", "-module-cache-path", str(stage / "modules"),
       str(chat / "ChatStreamCursor.swift"), str(chat / "FileDropReader.swift"),
       str(source), str(Path(__file__).with_suffix(".swift")), "-o", str(binary)]
print("+", *cmd, flush=True)
subprocess.run(cmd, env=env, timeout=120, check=True)
raise SystemExit(subprocess.run([str(binary), *SIMPLIFIED], env=env, timeout=30).returncode)
