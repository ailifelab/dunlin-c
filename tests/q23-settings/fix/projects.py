"""从当前项目源码截取正式逻辑，链接原 SDK。只在独立临时目录构造身份。"""
from pathlib import Path
import hashlib, os, subprocess, sys, tempfile
repo = Path.cwd()
out = repo / "reports/q23/settings/fix"
work = out.parent / ".work"
out = Path(os.environ["Q23_PROJECT_RUN"]).resolve()
assert out.parent == repo / "reports/q23/settings/fix" and not (out / "Proof.generated.swift").exists()
assert sys.platform == "darwin" and Path(os.environ["HOME"]) == work / "home"
lib = repo / "build/q23-a/libdunlin-test.dylib"
sys.path.insert(0, str(repo / "tests"))
sys.argv = [__file__, "unused", str(lib)]
from cli_desktop_workspace_plus import workspace_ready, read, ws_sql
app = repo / "dunlin-copilot/macos/Sources/DunlinApp"
def load(path):
    data = path.read_bytes()
    print(hashlib.sha256(data).hexdigest(), path.relative_to(repo))
    return data
load(lib)
store, views, base, models = [load(app / name).decode() for name in (
    "Workspace/ProjectStore.swift", "Workspace/ProjectViews.swift", "Workspace/WorkspaceStore.swift", "Providers/Models.swift")]
def cut(source, start, end):
    i = source.index(start)
    return source[i:source.index(end, i)]
src = out / "Proof.generated.swift"
src.write_text("\n".join([
    "import AppKit\nimport CDesktop\nimport CryptoKit",
    cut(base,"final class NativeStoreReference:", "final class NativeIdentityReference:"),
    cut(models,"struct Chat: Codable","struct DesktopIdentity:"),
    cut(views,"struct ProjectFilter:", "struct ProjectsView:"),
    cut(views,"struct ChatCleanupPreview:", "struct ChatCleanupView:"),
    cut(store,"enum ProjectRemovalMode:", "extension WorkspaceStore {"),
    "@MainActor final class WorkspaceStore {",
    cut(base,"  nonisolated func decode<", "  func reload(refreshMessages:"),
    cut(store,"  nonisolated func projectRemovalReview(", "  func updateChat("), "}",
    load(repo / "tests/q23-settings/fix/Proof.swift").decode()]))
assert b"dc_read_macos_preferences" not in load(src)
exe = work / "projects"
args = ["swiftc","-parse-as-library","-swift-version","5","-I",str(app.parent/"CDesktop"),"-Xcc","-Iinclude",str(src),str(lib),"-o",str(exe)]
print(*args)
subprocess.run(args, check=True)
load(exe)
for mode in ("cancel","draft","member","rollback","keep","archive","delete"):
    with tempfile.TemporaryDirectory(dir=work) as tmp:
        folder = Path(tmp)
        root = workspace_ready(folder,history=True)
        marker = folder / "owned-work/stay"
        marker.write_text("unchanged")
        if mode == "rollback":
            with ws_sql(root) as db:
                db.execute("CREATE TRIGGER stop_remove BEFORE DELETE ON projects BEGIN SELECT RAISE(ABORT,'private-write'); END")
                db.commit()
        print("scenario", mode)
        history = read(root,"chat.messages",chat="origin")
        outside = read(root,"chat.messages",chat="other")
        subprocess.run([exe,root,mode],check=True,timeout=30)
        assert marker.read_text()=="unchanged" and read(root,"chat.messages",chat="other")==outside
        assert bool(read(root,"projects.list")) == (mode not in ("keep","archive","delete"))
        if mode != "delete":
            assert read(root,"chat.messages",chat="origin")==history
            assert read(root,"chats.metadata",id="origin")["draft"] == ("private-xxxxx" if mode=="draft" else "private-draft")
            if mode in ("keep","archive"):
                for key in ("first","second","third","origin"):
                    link = read(root,"chats.workspace.get",chat=key)
                    assert link["available"] and link["path"] == str(marker.parent) and not link["project"]
        print("PASS reopened",mode,"outside history and file unchanged")
