#!/usr/bin/env python3
"""Run the production Swift batch sequence and summary with delayed fixture replies."""
from hashlib import sha256
from pathlib import Path
import re
import subprocess
import tempfile
from macos_language_support import SIMPLIFIED, language_bridge, swift_label

root = Path(__file__).resolve().parents[1]
source = root / "dunlin-copilot/macos/Sources/DunlinApp/Agent/GrantStore.swift"
raw = source.read_bytes()
text = raw.decode()
sequence = text.split("  private func revokeBatch(at index:Int) {", 1)[1].split(
    "\n  private func retryBatchItem", 1
)[0]
item = re.search(r"^private struct PermissionRevokeItem[^\n]*", text, re.MULTILINE)[0]
if not item.endswith("}"):
    item = text[text.index(item):].split("\n}", 1)[0] + "\n}"
summary = re.search(r"^  private var batchSummary: String \{.*?^  \}", text, re.MULTILINE | re.DOTALL)
label = re.search(r'^          Text\(([^\n]*?)\)\.foregroundStyle\(\.secondary\)$',
                  text[text.index('Text(' + swift_label("批量撤销结果") + ')'):], re.MULTILINE)[1]

scaffold = """
import Foundation

private struct PlatformGrant { let id: String; let state: String }
private struct Reply { let data: [PlatformGrant]?; let ok = true; let error: String? = nil }
@propertyWrapper private final class FixtureState<Value> {
  var wrappedValue: Value
  init(wrappedValue: Value) { self.wrappedValue = wrappedValue }
}
private struct Fixture {
  let batchSelection = ["one", "two", "three"].map { PlatformGrant(id: $0, state: "active") }
  let alive = true
  @FixtureState var revoking = true
  @FixtureState var batchStopped = false
  @FixtureState var batchResults: [PermissionRevokeItem] = []
  @FixtureState var requests: [String] = []
  @FixtureState var reloads = 0
  @FixtureState var pending: (() -> Void)? = nil
  func reload() { reloads += 1 }
  func permissionTitle(_ row: PlatformGrant) -> String { row.id }
  func state(_ row: PlatformGrant) -> String { row.state }
  func revokeInScope(_ row: PlatformGrant, completion: @escaping (Reply) -> Void) {
    precondition(pending == nil)
    requests.append(row.id)
    pending = { completion(Reply(data: [PlatformGrant(id: row.id, state: "needs_user")])) }
  }
  func settlePending() {
    let callback = pending!
    pending = nil
    callback()
  }
  func start() { revokeBatch(at: 0) }
"""
scenarios = """
private let normal = Fixture()
normal.start()
for id in ["one", "two", "three"] {
  precondition(normal.requests.last == id)
  normal.settlePending()
}
precondition(normal.requests == ["one", "two", "three"] && normal.reloads == 1 && !normal.revoking)
precondition(normal.batchResults.map(\\.result) == Array(repeating: "needs_user", count: 3))
print("normal: \\(normal.display)")
precondition(normal.display == "已结算 3 / 3 项")

private let stopped = Fixture()
stopped.start()
precondition(stopped.requests == ["one"] && stopped.batchResults.isEmpty && stopped.revoking)
stopped.batchStopped = true
stopped.settlePending()
precondition(stopped.requests == ["one"] && stopped.pending == nil && stopped.reloads == 1 && !stopped.revoking)
precondition(stopped.batchResults.map(\\.id) == ["one", "two", "three"])
precondition(stopped.batchResults.map(\\.result) == [
  "needs_user", "未执行 · 已停止后续项目", "未执行 · 已停止后续项目"
])
print("stopped: \\(stopped.display)")
guard stopped.display == "已结算 1 / 3 项 · 未执行 2 项" else { exit(1) }
print("PASS delayed stop settles one item and dispatches no later requests; normal batch settles all three")
"""

scratch_root = root / "build/desktop"
scratch_root.mkdir(parents=True, exist_ok=True)
with tempfile.TemporaryDirectory(prefix="stopped-grant-summary.", dir=scratch_root) as directory:
    scratch = Path(directory)
    (scratch / "OWNER").write_text("DEV-06 stopped grant summary Swift regression. Remove on exit.\n")
    generated = scratch / "main.swift"
    generated.write_text(
        scaffold + (summary[0] + "\n" if summary else "")
        + f"  var display: String {{ {label} }}\n"
        + "  private func revokeBatch(at index:Int) {" + sequence + "\n}\n"
        + item + "\n" + scenarios
    )
    print(f"GrantStore.swift SHA-256 {sha256(raw).hexdigest()}", flush=True)
    print(f"Extracted probe SHA-256 {sha256(generated.read_bytes()).hexdigest()}", flush=True)
    binary = scratch / "probe"
    subprocess.run(["xcrun", "swiftc", *language_bridge(scratch), "-swift-version", "5", "-warnings-as-errors",
                    str(generated), "-o", str(binary)], check=True)
    raise SystemExit(subprocess.run([str(binary), *SIMPLIFIED]).returncode)
