"""离屏执行聊天检索设置的实际操作和回执处理，不创建窗口或访问用户存储。"""
import argparse
import hashlib
import os
from pathlib import Path
import subprocess
from macos_language_support import SIMPLIFIED, language_bridge, swift_label


def read(path):
    data = path.read_bytes()
    print(path.name, hashlib.sha256(data).hexdigest(), flush=True)
    return data.decode()


def section(source, start, end):
    first = source.index(start)
    return source[first:source.index(end, first + len(start))]


def action(source, label):
    start = source.index("{", source.index(label)) + 1
    return source[start:source.index("}", start)]


parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument("out", type=Path)
out = parser.parse_args().out.resolve()
out.mkdir(mode=0o700, parents=True, exist_ok=False)
root = Path(__file__).resolve().parents[1]
app = root / "dunlin-copilot/macos/Sources/DunlinApp"
view = read(app / "Knowledge/IndexSettingsView.swift")
models = read(app / "Providers/Models.swift")
fixture = read(Path(__file__).with_suffix(".swift"))
sheet = section(view, ".sheet(isPresented:$editingQuota)", ".alert(item:$action)")

# 只替换视图容器和消息队列。沿用按钮的实际动作，避免测试遗漏提交前关闭编辑框的错误。
for marker, body in (
    ("STATUS_TYPE", section(models, "struct HistoryIndexStatus:", "\n}") + "\n}"),
    ("STORE_ACTIONS", section(view, "  func reloadIndexStatus()", "\n}\nstruct IndexSettingsView:")),
    ("VIEW_ACTIONS", section(view, "  private func change(", "  private func row<")),
    ("STATUS_TEXT", section(view, "  private func statusText(", "  var body: some View")),
    ("OPEN_QUOTA", action(view, 'Button(' + swift_label("自定容量…") + ')')),
    ("CANCEL_QUOTA", action(sheet, 'Button(' + swift_label("取消") + ')')),
    ("APPLY_QUOTA", action(sheet, 'Button(' + swift_label("应用配额") + ')')),
    ("AUTO_QUOTA", action(view, 'Button(' + swift_label("自动管理（64 MiB）") + ')')),
    ("CLEAR_INDEX", action(view, '.destructive(Text(' + swift_label("清除索引") + '))')),
    ("RELOAD_STATUS", action(view, 'Button(' + swift_label("重新读取") + ')')),
    ("RESET_IDENTITY", action(view, ".onChange(of:store.identityEpoch)").split(" in ", 1)[1]),
):
    assert fixture.count(marker) == 1, marker
    fixture = fixture.replace(marker, body)

src = out / "IndexFeedback.swift"
binary = out / "index-feedback"
src.write_text(fixture)
for name in ("home", "tmp", "modules", "cache"):
    (out / name).mkdir(mode=0o700)
env = {k: os.environ[k] for k in ("PATH", "DEVELOPER_DIR", "SDKROOT") if k in os.environ}
env.update(HOME=str(out / "home"), CFFIXED_USER_HOME=str(out / "home"), TMPDIR=str(out / "tmp") + "/",
           XDG_CACHE_HOME=str(out / "cache"), CLANG_MODULE_CACHE_PATH=str(out / "modules"),
           SWIFT_MODULECACHE_PATH=str(out / "modules"))
subprocess.run(["swiftc", *language_bridge(out, env), "-parse-as-library", "-swift-version", "5", "-warnings-as-errors",
                "-module-cache-path", out / "modules", src, "-o", binary],
               cwd=out, env=env, check=True, timeout=120)
print(binary.name, hashlib.sha256(binary.read_bytes()).hexdigest(), flush=True)
result = subprocess.run([binary, *SIMPLIFIED], cwd=out, env=env, timeout=15)
bindings = (".interactiveDismissDisabled(saving)" in sheet and ".disabled(saving)" in sheet
            and "Text(store.indexWarning)" in sheet and "TextField(" in sheet and "$quota" in sheet)
print("PASS" if bindings else "FAIL", "保存中限制编辑及关闭，容量弹窗可显示失败说明")
raise SystemExit(result.returncode or int(not bindings))
