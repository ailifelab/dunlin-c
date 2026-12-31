"""离屏执行目标编辑、网页搜索保存与回读逻辑。仅替换界面状态容器和宿主回调。"""
import argparse
import hashlib
import os
from pathlib import Path
import subprocess
import tempfile
from macos_language_support import SIMPLIFIED, language_bridge, static_labels, swift_label

root = Path(__file__).resolve().parents[1]
app = root / "dunlin-copilot/macos/Sources/DunlinApp"
parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument("out", type=Path)
args = parser.parse_args()
out = args.out.resolve()
out.mkdir(mode=0o700, parents=True, exist_ok=False)


def section(text, start, end):
    pos = text.index(start)
    return text[pos:text.index(end, pos + len(start))]


def read(path):
    data = path.read_bytes()
    print(path.name, hashlib.sha256(data).hexdigest(), flush=True)
    return data.decode()


goal = read(app / "Chat/ChatGoalView.swift")
web = read(app / "Settings/WebSearchSettingsView.swift")
fixture = read(Path(__file__).with_suffix(".swift"))
# 状态正确也可能没有可用的界面入口，单独核对可见草稿与操作绑定。
preview = section(goal, 'Text(' + swift_label("我的草稿 · 总轮数 {0}")[:-1] + ',', '} else if editing != nil || canCreate')
assert r"\(roundLimit)" in preview and "Text(verbatim: objective).textSelection(.enabled)" in preview
assert 'Button("恢复我的草稿", action: restoreDraft)' in static_labels(goal) and ".disabled(!canRestore)" in goal
assert 'Button("查看最新版本", action: refresh)' in static_labels(goal)
assert 'Button("重新读取") { refresh() }' in static_labels(web) and 'Text(message).accessibilityIdentifier("web-search.result")' in web
print("PASS 草稿、回执和手动操作入口的源码绑定", flush=True)

for marker, code in (
    ("GOAL_TYPES", section(goal, "struct ChatGoal: Decodable", "extension WorkspaceStore")),
    ("GOAL_STATE", section(goal, "  @State private var goal:", "  init(chat:")),
    ("GOAL_RULES", section(goal, "  private var canCreate:", "  var body:")),
    ("EDIT_ACTION", section(goal, 'Button(' + swift_label("编辑目标…") + ') {', '\n      }').split("{", 1)[1]),
    ("GOAL_ACTIONS", goal[goal.index("  private func saveEdit()"):goal.rindex("\n}")]),
    ("WEB_RECEIPT", section(web, "private struct WebSearchUpdate", "struct WebSearchSettingsView:")),
    ("WEB_STATE", section(web, "  @State private var settings:", "  var body:")),
    ("WEB_RESET", section(web, ".onChange(of: store.identityEpoch) {", "\n    }\n  }").split("{", 1)[1]),
    ("WEB_ACTIONS", section(web, "  private nonisolated static func readConfiguration(", "  private func checkCredential(")
                    + web[web.index("  private func refresh("):web.rindex("\n}")]),
):
    assert fixture.count(marker) == 1
    fixture = fixture.replace(marker, code)

source, binary = out / "Feedback.swift", out / "feedback"
source.write_text(fixture)
with tempfile.TemporaryDirectory(dir=out) as scratch:
    work = Path(scratch)
    for name in ("home", "tmp", "modules"):
        (work / name).mkdir(mode=0o700)
    env = {k: os.environ[k] for k in ("PATH", "SDKROOT", "DEVELOPER_DIR") if k in os.environ}
    env.update(HOME=str(work / "home"), CFFIXED_USER_HOME=str(work / "home"),
               TMPDIR=str(work / "tmp") + "/", CLANG_MODULE_CACHE_PATH=str(work / "modules"),
               SWIFT_MODULECACHE_PATH=str(work / "modules"))
    subprocess.run(["swiftc", *language_bridge(work, env), "-swift-version", "5", "-parse-as-library", "-warnings-as-errors",
                    "-module-cache-path", work / "modules", "-I", app.parent / "CDesktop",
                    "-I", root / "include", source, "-o", binary],
                   cwd=work, env=env, check=True, timeout=120)
    print("feedback", hashlib.sha256(binary.read_bytes()).hexdigest(), flush=True)
    raise SystemExit(subprocess.run([binary, *SIMPLIFIED], cwd=work, env=env, timeout=15).returncode)
