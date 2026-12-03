#!/usr/bin/env python3
"""Headless DEV-12 late replies; compile production Swift using test-only VFS hooks.

Usage: python3 -B tests/macos_context_source_late.py SDK NEW_OWNED_STAGE
No Xcode, dependency build, UI application, credentials or external peer is used.
The SDK is borrowed read-only. Logs and compressed overlay inputs survive cleanup.
"""
import argparse
import ctypes as C
import hashlib
import json
import os
from pathlib import Path
import platform
import shutil
import signal
import sqlite3
import subprocess
import sys
import tarfile
import time


ROOT = Path(__file__).resolve().parents[1]
APP = ROOT / "dunlin-copilot/macos/Sources/DunlinApp"
OWNER = "Codex DEV-12 headless context-source late callback regression"


def sha(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def wire(value):
    return json.dumps(value, ensure_ascii=False, separators=(",", ":")).encode()


def replace_once(text, old, new):
    if text.count(old) != 1:
        raise RuntimeError("production test seam moved: " + old[:100])
    return text.replace(old, new, 1)


def action(text, start, end, method):
    """Lift an unchanged production action, never maintain its implementation here."""
    first = text.index(start) + len(start)
    last = text.index(end, first)
    original = text[first:last]
    return text[:first] + method + "(row)" + text[last:], original


def overlay(work):
    files = {}
    path = APP / "Settings/ContextSettingsView.swift"
    text = path.read_text()
    # Only the context picker gets detached state cells; no SwiftUI view is mounted.
    first, last = text.index("struct ContextSettingsView:"), text.index("struct ContextStrategiesView:")
    picker = text[first:last]
    picker = replace_once(picker, "@EnvironmentObject var store: WorkspaceStore", "@ObservedObject var store: WorkspaceStore")
    picker = picker.replace("@State private var ", "@LateState private var ")
    picker, opening = action(picker, 'Button("查看记录与来源…") {', '\n            }\n            if !row.error', "lateOpen")
    picker, applying = action(picker, 'Button("应用选择"){', '\n          }.disabled', "lateApply")
    # Preview and lifecycle hooks also invoke the original actions unchanged.
    picker, previewing = action(picker, 'Button("查看完整原文…") {', ' }\n                    .accessibilityIdentifier', "latePreview")
    picker = replace_once(picker, "latePreview(row)", "latePreview(item)")
    # Keep the original checkbox setter too; the fixture calls the same setter.
    choose_first = picker.index("set: {", picker.index("ForEach(sources)")) + len("set: {")
    choose_end = picker.index("\n                  ))", choose_first)
    choose_last = picker.rindex("}", choose_first, choose_end)
    choosing = picker[choose_first:choose_last].replace("$0", "value")
    picker = picker[:choose_first] + " lateSetSelection(item, $0) " + picker[choose_last:]
    picker = replace_once(picker, "  private func reload() {", "  func reload() {")
    hooks = """
  func lateOpen(_ row: CompactionRecord) {OPEN}
  func lateApply(_ row: CompactionRecord) {APPLY}
  private func latePreview(_ item: ContextSource) {PREVIEW}
  private func lateSetSelection(_ item: ContextSource, _ value: Bool) {CHOOSE}
  func latePreviewFirst() { if let item = sources.first { latePreview(item) } }
  func lateSelectFirst() { if let item = sources.first { lateSetSelection(item, true) } }
  var lateRows: [CompactionRecord] { records }
  var lateSummary: String { summary }
  var lateSources: [String] { sources.map(\\.text) }
  var latePreviewText: String? { previewSource?.text }
  var lateReading: Int64? { reading?.id }
""".replace("OPEN", opening).replace("APPLY", applying).replace("PREVIEW", previewing).replace("CHOOSE", choosing)
    # Append inside the actual type, leaving callbacks and reload guards intact.
    end = picker.rindex("\n}")
    picker = picker[:end] + hooks + picker[end:]
    files[path] = text[:first] + picker + text[last:]

    path = APP / "Settings/SettingsView.swift"
    files[path] = replace_once(path.read_text(), "ContextSettingsView(openStrategies:", "ContextSettingsView(store:store,openStrategies:")

    path = APP / "Workspace/ProjectStore.swift"
    # Hold either before the real request guard or after it, independently. The
    # latter proves the picker guard rather than relying on the outer request gate.
    # Read and wrap the actual production dispatch body. In particular, no epoch
    # comparison or completion guard is implemented independently by this test.
    text = path.read_text()
    first = text.index("      DispatchQueue.main.async", text.index("  func workspaceRequest"))
    last = text.index("\n", first)
    original = text[first:last]
    dispatch = original.strip()
    prefix = "DispatchQueue.main.async {"
    if not dispatch.startswith(prefix) or not dispatch.endswith("}"):
        raise RuntimeError("production request delivery seam moved")
    body = replace_once(dispatch[len(prefix):-1], "completion(result)",
                        "LateDelivery.schedule(.after, body: body, epoch: epoch, ok: result.ok) { completion(result) }")
    gated = "      DispatchQueue.main.async {\n        LateDelivery.schedule(.before, body: body, epoch: epoch, ok: result.ok) {" + body + "}\n      }"
    files[path] = replace_once(text, original, gated)

    path = APP / "Workspace/WorkspaceStore.swift"
    text = path.read_text()
    text = replace_once(text, "    openDesktop()\n  }\n\n  func retryWorkspaceLoad", "    // Fixture supplies an explicit owned C store; no host bootstrap.\n  }\n\n  func retryWorkspaceLoad")
    files[path] = text

    path = APP / "Platform/IdentityStore.swift"
    text = path.read_text()
    # Preserve the production identity transaction, epoch assignment and all
    # selector/draft/attachment resets. Suppress unrelated host service startup.
    text = replace_once(text, "      configureMCPVault(rawStore)\n      configureWebSearchVault(rawStore)",
                        "      // No native credential callbacks in this detached host.")
    text = replace_once(text, "        self.registerMemorySubjects()\n        self.configureExtensionAssets()\n        self.reloadProjects();self.reload()\n        self.prepareIndex()\n        self.reloadLocalIndex()\n        self.startInboundMCP()",
                        "        // No extensions, indexes or IPC service in the fixture.")
    files[path] = text

    entries = []
    for path, text in files.items():
        target = work / (path.stem + "-overlay.swift")
        target.write_text(text)
        entries.append(dict(type="file", name=str(path), **{"external-contents": str(target)}))
    vfs = work / "overlay.json"
    vfs.write_text(json.dumps(dict(version=0, **{"use-external-names": False}, roots=entries), indent=2))
    return vfs


def library(path):
    lib = C.CDLL(str(path))
    p, s = C.c_void_p, C.c_char_p
    for name, args, result in (
        ("dc_identity_open", [s], p), ("dc_identity_close", [p], None),
        ("dc_identity_request", [p, s], p), ("dc_open", [s], p),
        ("dc_close", [p], None), ("dc_bind_identity", [p, s], C.c_int),
        ("dc_transcript_restore", [p, s, s, s], C.c_int),
        ("dc_workspace_request", [p, s], p), ("dc_free", [p], None),
    ):
        fn = getattr(lib, name)
        fn.argtypes, fn.restype = args, result
    return lib


def request(lib, fn, handle, value):
    pointer = fn(handle, wire(value))
    if not pointer:
        raise RuntimeError("null C response")
    try:
        reply = json.loads(C.string_at(pointer))
    finally:
        lib.dc_free(pointer)
    if not reply.get("ok"):
        raise RuntimeError(reply)
    return reply["data"]


def seed(sdk, directory):
    directory.mkdir(mode=0o700)
    lib = library(sdk)
    catalog = lib.dc_identity_open(os.fsencode(directory))
    if not catalog:
        raise RuntimeError("identity catalog unavailable")
    try:
        request(lib, lib.dc_identity_request, catalog,
                dict(op="create", id="fixture-b", name="Synthetic B", kind="person", members=[]))
        rows = request(lib, lib.dc_identity_request, catalog, dict(op="list"))
    finally:
        lib.dc_identity_close(catalog)
    for row in rows:
        label = "A" if row["selected"] else "B"
        home = Path(row["directory"])
        db = lib.dc_open(os.fsencode(home))
        if not db:
            raise RuntimeError("fixture C store unavailable")
        try:
            assert lib.dc_bind_identity(db, row["id"].encode())
            messages = [dict(role="user", content=f"{label}-old-source — 合成原文"),
                        dict(role="assistant", content="old response"),
                        dict(role="user", content=f"{label}-new-source — 更新原文"),
                        dict(role="assistant", content="new response")]
            assert lib.dc_transcript_restore(db, b"chat", row["id"].encode(),
                                             wire(dict(title="Owned context", messages=messages)))
        finally:
            lib.dc_close(db)
        # Fixture-only historical metadata, following desktop_context_source_reinclude.py.
        # No C owner remains open while Python's SQLite connection writes.
        with sqlite3.connect(home / "conversations.sqlite") as sql:
            sql.execute("""INSERT INTO compaction_records
              (id,chat,source_hash,profile_hash,strategy,source_count,summary,before_bytes,after_bytes,status)
              VALUES(1,'chat','fixture-source','fixture-profile','recent',1,?,2048,512,'committed')""",
                        (label + "-old-summary",))
            sql.execute("INSERT INTO compact_sources VALUES('chat','fixture-source',0,?)",
                        (hashlib.sha256(messages[0]["content"].encode()).hexdigest(),))
        (home / "LATE-FIXTURE").write_text(OWNER)
    (directory / "identities.json").write_text(json.dumps(rows))


def revise(home, version):
    # Called in a separate process only while this identity is inactive in Swift.
    if (home / "LATE-FIXTURE").read_text() != OWNER or version not in ("old", "new"):
        raise RuntimeError("not an owned inactive fixture")
    seq = 0 if version == "old" else 2
    text = f"A-{version}-source — " + ("合成原文" if version == "old" else "更新原文")
    with sqlite3.connect(home / "conversations.sqlite") as sql:
        sql.execute("UPDATE compaction_records SET summary=? WHERE id=1 AND chat='chat'", (f"A-{version}-summary",))
        sql.execute("DELETE FROM compact_sources WHERE chat='chat'")
        sql.execute("INSERT INTO compact_sources VALUES('chat','fixture-source',?,?)", (seq, hashlib.sha256(text.encode()).hexdigest()))


def run(command, log, env, timeout):
    start = time.monotonic()
    with log.open("x") as output:
        output.write("COMMAND " + json.dumps(command) + "\n")
        output.flush()
        try:
            child = subprocess.Popen(command, cwd=ROOT, env=env, stdout=output,
                                     stderr=subprocess.STDOUT, start_new_session=True)
            code = child.wait(timeout=timeout)
        except subprocess.TimeoutExpired:
            output.write(f"TIMEOUT after {timeout}s\n")
            # The process group contains only this invocation and its compiler /
            # fixture SQL children; never terminate a shared build or SDK owner.
            os.killpg(child.pid, signal.SIGTERM)
            try:
                child.wait(timeout=3)
            except subprocess.TimeoutExpired:
                os.killpg(child.pid, signal.SIGKILL)
                child.wait(timeout=3)
            code = 124
        output.write(f"EXIT {code}; elapsed {time.monotonic()-start:.2f}s\n")
    print(log.read_text()[-3500:], flush=True)
    return code


def archive_evidence(stage, work, manifest):
    """Verify every archived member against its live bytes before cleanup."""
    paths = sorted(work.glob("*-overlay.swift")) + [work / "overlay.json", work / "sources.rsp", work / "regression"]
    paths = [path for path in paths if path.is_file()]
    if manifest["results"].get("compile") == 0 and work / "regression" not in paths:
        raise RuntimeError("successful compile has no executable to preserve")
    members = {}
    for path in paths:
        if path.is_symlink():
            raise RuntimeError("evidence must be an owned regular file: " + str(path))
        members[path.name] = dict(sha256=sha(path), bytes=path.stat().st_size)
    if "executable" in manifest and members.get("regression") != manifest["executable"]:
        raise RuntimeError("executable changed after compilation")
    archive_path = stage / "overlay-inputs.tar.gz"
    evidence = manifest["archive"] = dict(path=archive_path.name, members=members, verified=False)
    with tarfile.open(archive_path, "x:gz") as archive:
        for path in paths:
            archive.add(path, arcname=path.name)
    evidence.update(sha256=sha(archive_path), bytes=archive_path.stat().st_size)
    # Read the complete compressed archive back; hashes alone cannot establish
    # that tar actually retained the intended file bytes or member identities.
    with tarfile.open(archive_path, "r:gz") as archive:
        if archive.getnames() != list(members):
            raise RuntimeError("archive member inventory mismatch")
        for path in paths:
            member = archive.getmember(path.name)
            if not member.isfile() or member.size != members[path.name]["bytes"]:
                raise RuntimeError("archive member type/size mismatch: " + path.name)
            with archive.extractfile(member) as stream:
                restored = stream.read()
            if (restored != path.read_bytes() or len(restored) != members[path.name]["bytes"]
                    or hashlib.sha256(restored).hexdigest() != members[path.name]["sha256"]):
                raise RuntimeError("archive member bytes mismatch: " + path.name)
    evidence["verified"] = True


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("sdk", type=Path)
    parser.add_argument("stage", type=Path)
    parser.add_argument("--sdk-sha256", required=True)
    args = parser.parse_args()
    sdk, stage = args.sdk.resolve(strict=True), args.stage.absolute()
    parent = ROOT / "build/desktop"
    parent.mkdir(parents=True, exist_ok=True)
    if stage.parent.resolve() != parent.resolve() or stage.is_symlink() or stage.exists():
        parser.error("stage must be a NEW immediate child of this checkout's build/desktop")
    if platform.system() != "Darwin" or sha(sdk) != args.sdk_sha256:
        parser.error("requires macOS and the explicitly provided SDK SHA-256")
    stage.mkdir(mode=0o700)
    (stage / "OWNER").write_text(OWNER + "\nBorrowed SDK belongs to parent; never remove it.\nRetain logs/overlay archive as test evidence; work/ is disposable.\n")
    work = stage / "work"
    work.mkdir()
    for name in ("home", "tmp", "modules"):
        (work / name).mkdir()
    env = dict(os.environ, HOME=str(work / "home"), CFFIXED_USER_HOME=str(work / "home"),
               TMPDIR=str(work / "tmp") + "/", CLANG_MODULE_CACHE_PATH=str(work / "modules"),
               DYLD_LIBRARY_PATH=str(sdk.parent), DUNLIN_LATE_PYTHON=sys.executable,
               DUNLIN_LATE_RUNNER=str(Path(__file__).resolve()))
    manifest = dict(sdk=str(sdk), sdk_sha256=sha(sdk), environment=platform.platform(),
                    source_head=subprocess.check_output(["git", "rev-parse", "HEAD"], cwd=ROOT, text=True).strip(),
                    disk_available_before=shutil.disk_usage(stage).free,
                    acceptance="Real request gate and picker reject successful stale replies for A->B and A->B->A, same chat/record IDs; no UI or model calls.", results={})
    try:
        vfs = overlay(work)
        sources = sorted(p for p in APP.rglob("*.swift") if p != APP / "App/App.swift")
        sources.append(ROOT / "tests/macos_context_source_late.swift")
        manifest["inputs"] = {str(p.relative_to(ROOT)): sha(p) for p in sources}
        manifest["inputs"][str(Path(__file__).relative_to(ROOT))] = sha(Path(__file__))
        source_list = work / "sources.rsp"
        source_list.write_text("\n".join(json.dumps(str(p)) for p in sources) + "\n")
        command = ["xcrun", "swiftc", "-parse-as-library", "-swift-version", "5", "-Onone",
                   "-whole-module-optimization", "-num-threads", "2", "-j", "2",
                   "-target", platform.machine() + "-apple-macos26.0", "-module-cache-path", str(work / "modules"),
                   "-vfsoverlay", str(vfs), "-I", str(ROOT / "dunlin-copilot/macos/Sources/CDesktop"),
                   "@" + str(source_list), str(sdk), "-o", str(work / "regression")]
        code = run(command, stage / "compile.log", env, 300)
        manifest["results"]["compile"] = code
        if code:
            return code
        binary = work / "regression"
        manifest["executable"] = dict(sha256=sha(binary), bytes=binary.stat().st_size)
        for mode in ("candidate", "negative-control"):
            data = work / mode
            seed(sdk, data)
            code = run([str(work / "regression"), "--data-dir", str(data), mode], stage / (mode + ".log"), env, 60)
            manifest["results"][mode] = code
            if mode == "candidate" and code != 0:
                return 1
            if mode == "negative-control" and (code != 1 or "FAIL stale reply changed picker" not in (stage / (mode + ".log")).read_text()):
                raise RuntimeError("the compromised-epoch negative control did not fail for the expected reason")
        print("PASS candidate and expected-failing compromised-epoch control", flush=True)
        return 0
    finally:
        # A failed archive/readback leaves all originals in work/ for recovery.
        try:
            archive_evidence(stage, work, manifest)
            manifest["removed_work_bytes"] = sum(p.stat().st_size for p in work.rglob("*") if p.is_file())
            # Persist the verified artifact/member identities before deletion.
            (stage / "result.json").write_text(json.dumps(manifest, ensure_ascii=False, indent=2) + "\n")
            shutil.rmtree(work)
        except Exception as error:
            manifest["cleanup_error"] = str(error)
            raise
        finally:
            manifest["work_retained"] = work.exists()
            manifest["disk_available_after"] = shutil.disk_usage(stage).free
            manifest["sdk_unchanged"] = sha(sdk) == args.sdk_sha256
            manifest["source_drift"] = [p for p, digest in manifest.get("inputs", {}).items() if sha(ROOT / p) != digest]
            manifest["retained"] = {p.name: sha(p) for p in sorted(stage.iterdir()) if p.is_file() and p.name != "result.json"}
            (stage / "result.json").write_text(json.dumps(manifest, ensure_ascii=False, indent=2) + "\n")
        print("Evidence:", stage, flush=True)
        if not manifest["sdk_unchanged"] or manifest["source_drift"]:
            raise RuntimeError("borrowed SDK or production/test inputs changed during the run")


if __name__ == "__main__":
    if len(sys.argv) == 4 and sys.argv[1] == "--revise-a":
        revise(Path(sys.argv[2]).resolve(strict=True), sys.argv[3])
    else:
        raise SystemExit(main())
