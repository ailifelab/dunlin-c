#!/usr/bin/env python3
"""Run the macOS Settings selection logic with queued extension inventory replies."""

import argparse
from pathlib import Path
import subprocess
import sys
from macos_language_support import SIMPLIFIED, language_bridge


parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument("stage", type=Path)
args = parser.parse_args()
root = Path(__file__).resolve().parents[1]
app = root / "dunlin-copilot/macos/Sources/DunlinApp"
settings = (app / "Settings/ContextSettingsView.swift").read_text()
extensions = (app / "Extensions/ExtensionsView.swift").read_text()

# Compile the actual inventory decoder, matching and completion code. Supply a
# detached Binding instead of hosting SwiftUI and deliver replies in test order.
extension_types = (
    extensions[extensions.index("struct ExtensionEngines:"):extensions.index("func extensionEnablePermissionDescription")]
    + extensions[extensions.index("struct ExtensionVersion:"):extensions.index("struct ExtensionFault:")]
)
inventory = settings[settings.index("struct ContextStrategyInventory"):settings.index("struct ContextSettingsView")]
selection = settings[settings.index("  private var savedStrategyAvailable"):settings.index("  let openStrategies")]
manager_selection = settings[settings.index("  private func chooseExternal"):settings.index("  private func install(host:")]
selection = selection.replace("$strategyInventory", "inventoryBinding")
manager_selection = manager_selection.replace("$strategyInventory", "inventoryBinding")

harness = r"""
struct Preferences {
  var strategy = "recent"
  var external: [String: String]?
}
struct Reply<T> {
  let ok: Bool
  let data: T?
}
@MainActor final class WorkspaceStore {
  var identityEpoch: Int64 = 1
  var issue = ""
  var contextPreferences = Preferences()
  var replies: [(Reply<[ExtensionRow]>) -> Void] = []

  func extensionRequest(_ fields: [String: String], as: [ExtensionRow].Type,
                        completion: @escaping (Reply<[ExtensionRow]>) -> Void) {
    precondition(fields == ["op": "extensions.list"])
    replies.append(completion)
  }
}

@MainActor final class InventoryStorage {
  var inventory = ContextStrategyInventory()
}

@MainActor struct SettingsHarness {
  let store = WorkspaceStore()
  let inventoryStorage = InventoryStorage()
  var strategyInventory: ContextStrategyInventory {
    get { inventoryStorage.inventory }
    nonmutating set { inventoryStorage.inventory = newValue }
  }
  var inventoryBinding: Binding<ContextStrategyInventory> {
    Binding(get: { strategyInventory }, set: { strategyInventory = $0 })
  }

  var issue: String {
    get { store.issue }
    nonmutating set { store.issue = newValue }
  }
  var extensions: [ExtensionRow] { strategyInventory.rows(for: store.identityEpoch) ?? [] }
  func refresh() { reloadStrategyInventory() }
  func choose(_ strategy: String) { defaultStrategy.wrappedValue = strategy }
  func chooseInManager(_ row: ExtensionRow) { chooseExternal(row) }
  var available: Bool { savedStrategyAvailable }

  func reply(_ rows: [ExtensionRow]?, ok: Bool = true, at index: Int = 0) {
    store.replies.remove(at: index)(Reply(ok: ok, data: rows))
  }
"""

driver = r"""
}

func row(source: String = "fixture", package: String = "extractor", version: String = "1",
         enabled: Bool = true, active: Bool = true, quarantined: Bool = false,
         reason: String = "", strategy: String = "extractive-v1", hasVersion: Bool = true) throws -> ExtensionRow {
  let manifest: [String: Any] = [
    "contextStrategy": strategy, "packageId": package, "version": version,
    "kind": "plugin", "engines": ["host": "python"], "capabilities": []
  ]
  let selected: [String: Any] = [
    "version": version, "digest": String(repeating: "a", count: 64),
    "manifest": manifest, "quarantined": quarantined, "reason": reason
  ]
  let record: [String: Any] = [
    "source": source, "package": package, "version": version, "enabled": enabled,
    "active": active, "runtimeID": "test", "versions": hasVersion ? [selected] : []
  ]
  return try JSONDecoder().decode(ExtensionRow.self, from: JSONSerialization.data(withJSONObject: record))
}

@main struct Regression {
  @MainActor static func main() throws {
    let settings = SettingsHarness()
    let store = settings.store
    let reference = ["source": "fixture", "package": "extractor", "version": "1"]
    let exact = try row()
    let disabled = try row(enabled: false, active: false)
    store.contextPreferences.external = reference

    settings.choose("external")
    precondition(!settings.available && store.replies.isEmpty && store.contextPreferences.strategy == "recent")
    let unavailable = try [
      row(source: "other"), row(package: "other"), row(version: "2"), disabled,
      row(active: false), row(quarantined: true), row(reason: "dsh_environment_not_ready"),
      row(reason: "missing_catalog_dependency"), row(strategy: "other"), row(hasVersion: false)
    ]
    for candidate in unavailable {
      settings.refresh()
      settings.reply([candidate])
      settings.choose("external")
      precondition(!settings.available && store.replies.isEmpty && store.contextPreferences.strategy == "recent")
    }
    settings.refresh()
    settings.reply([exact], ok: false)
    settings.choose("external")
    precondition(!settings.available && store.replies.isEmpty && store.contextPreferences.strategy == "recent")
    print("PASS unchecked, mismatched, disabled, inactive, quarantined, blocked and failed inventory denies selection")

    settings.refresh()
    settings.reply([exact])
    precondition(settings.available)
    settings.choose("external")
    precondition(!settings.available && store.contextPreferences.strategy == "recent")
    settings.reply([disabled])
    precondition(!settings.available && store.contextPreferences.strategy == "recent")
    precondition(store.contextPreferences.external == reference)
    settings.refresh()
    settings.reply([exact])
    settings.choose("external")
    settings.reply([exact])
    precondition(settings.available && store.contextPreferences.strategy == "external")
    settings.refresh()
    settings.reply([disabled])
    precondition(!settings.available && store.contextPreferences.strategy == "external")
    precondition(store.contextPreferences.external == reference)
    print("PASS selection rechecks exact version, re-enable restores choice, selected unavailable pin is retained")

    settings.choose("recent")
    settings.reply([exact])
    settings.choose("external")
    settings.choose("semantic")
    settings.reply([exact], at: 1)
    settings.reply([disabled])
    precondition(settings.available && store.contextPreferences.strategy == "semantic")

    settings.choose("external")
    store.identityEpoch += 1
    precondition(!settings.available)
    settings.refresh()
    settings.reply([disabled], at: 1)
    settings.reply([exact])
    precondition(!settings.available && store.contextPreferences.strategy == "semantic")

    settings.refresh()
    settings.reply([exact])
    settings.choose("external")
    store.contextPreferences.external = ["source": "other", "package": "extractor", "version": "1"]
    settings.reply([exact])
    precondition(!settings.available && store.contextPreferences.strategy == "semantic")

    store.contextPreferences.external = reference
    settings.refresh()
    settings.reply([exact])
    settings.choose("external")
    settings.strategyInventory = ContextStrategyInventory()  // Settings screen dismissed.
    settings.reply([exact])
    precondition(!settings.available && store.contextPreferences.strategy == "semantic")
    print("PASS late replies after built-in choice, identity change, reference change or dismissal cannot select a strategy")

    let newer = try row(version: "2")
    let newerRef = ["source": "fixture", "package": "extractor", "version": "2"]
    settings.chooseInManager(newer)
    precondition(store.replies.isEmpty)
    settings.refresh()
    settings.reply([newer])
    settings.chooseInManager(newer)
    settings.reply([exact])
    precondition(store.contextPreferences.external == reference && store.contextPreferences.strategy == "semantic")
    precondition(!settings.issue.isEmpty)
    settings.refresh()
    settings.reply([newer])
    settings.chooseInManager(newer)
    settings.reply([newer])
    precondition(store.contextPreferences.external == newerRef && store.contextPreferences.strategy == "external")
    print("PASS manager refuses a changed version and preserves the prior pin until the new exact version is verified")
  }
}
"""

stage = args.stage.resolve()
stage.mkdir(parents=True, exist_ok=True)
source = stage / "context-strategy.swift"
source.write_text("import Foundation\nimport SwiftUI\n" + extension_types + inventory + harness + selection + manager_selection + driver)
binary = stage / "context-strategy"
command = [
    "xcrun", "swiftc", *language_bridge(stage), "-parse-as-library", "-swift-version", "5",
    "-target", "arm64-apple-macos26.0",
    "-module-cache-path", str(stage / "swift-cache"), str(source), "-o", str(binary),
]
print("+", *command, flush=True)
subprocess.run(command, check=True)
sys.exit(subprocess.run([str(binary), *SIMPLIFIED], check=False).returncode)
