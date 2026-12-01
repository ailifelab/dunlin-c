#!/usr/bin/env python3
"""Run the production Swift configuration-removal and credential routing bodies."""
from pathlib import Path
import subprocess
import sys

root = Path(__file__).resolve().parents[1]
source = Path(sys.argv[2]) if len(sys.argv) > 2 else root / 'dunlin-copilot/macos/Sources/DunlinApp'
out = Path(sys.argv[1]).resolve()
assert out.is_dir()
registry = (source / 'Settings/ConfigRegistryStore.swift').read_text()
credentials = (source / 'Platform/CredentialAndCallbacks.swift').read_text()
remove = registry[registry.index('  func deleteConfiguration('):registry.index('  func applyModelCapabilities(')]
purge = credentials[credentials.index('func deleteProviderCredential('):credentials.index('func migrateCredentialForCommand(')]
fixture = r'''
import Foundation

struct ProviderProfile {
  let id: String
  let name: String
  let keychainID: String
}
struct ModelProfile {
  let id: String
  let name: String
  let keychainID: String
  let providerID: String?
}
class Button { var keyEquivalent = "" }
class Window { var defaultButtonCell: Int? }
class NSAlert {
  enum Response { case alertFirstButtonReturn, cancel }
  static var response = Response.alertFirstButtonReturn
  var messageText = "", informativeText = ""
  var buttons: [Button] = [], window = Window()
  func addButton(withTitle: String) { buttons.append(Button()) }
  func runModal() -> Response { Self.response }
}
class WorkspaceStore {
  var profiles: [ModelProfile] = [], providers: [ProviderProfile] = []
  var configurationReady = true, busy = false, configSaving = false, checkingConnection = false
  var identityEpoch = 1, configRevision = 1, saveOK = true
  func saveConfiguration(models: [ModelProfile], providers: [ProviderProfile],
                         completion: (Bool, String) -> Void) {
    if saveOK { profiles = models; self.providers = providers }
    completion(saveOK, saveOK ? "" : "rejected")
  }
}

struct Vault { let interactive: Bool }
var legacy: Set<String> = [], shared: Set<String> = []
var group: String? = "fixture.group"
var purgeFailure = false
var trace: [String] = []
func withDataModelVault<T>(allowInteraction: Bool, _ call: (inout Vault, String?) -> T) -> T {
  var options = Vault(interactive: allowInteraction)
  return call(&options, group)
}
func dc_macos_vault_delete_migrated(_ vault: inout Vault, _ group: String?, _ key: String) -> Int {
  trace.append("legacy:\(key):\(vault.interactive)")
  legacy.remove(key)
  if let group {
    precondition(group == "fixture.group")
    trace.append("shared:\(key):\(vault.interactive)")
    if purgeFailure { return 0 }
    shared.remove(key)
  }
  return 1
}

// The old GUI callback deletes from its currently selected vault only.
func saveCredential(_ id: String, _ value: String, allowInteraction: Bool) -> Bool {
  if group != nil { shared.remove(id) } else { legacy.remove(id) }
  return true
}
'''
main = r'''
let provider = ProviderProfile(id: "p", name: "owned provider", keychainID: "fixture-ref")
let other = ProviderProfile(id: "q", name: "second provider", keychainID: provider.keychainID)
let bound = ModelProfile(id: "t", name: "bound model", keychainID: provider.keychainID, providerID: provider.id)
let unbound = ModelProfile(id: "u", name: "standalone model", keychainID: provider.keychainID, providerID: nil)
func reset(_ providers: [ProviderProfile] = [provider]) -> WorkspaceStore {
  let store = WorkspaceStore()
  store.providers = providers
  store.profiles = [bound]
  legacy = [provider.keychainID, "other-ref"]
  shared = legacy
  trace = []
  purgeFailure = false
  group = "fixture.group"
  NSAlert.response = .alertFirstButtonReturn
  return store
}
func require(_ condition: Bool, _ message: String) {
  guard condition else { print("FAIL \(message)"); exit(1) }
}
func removeProvider(_ store: WorkspaceStore, _ assertResult: (Bool, String) -> Void) {
  var reply: (Bool, String)?
  store.deleteConfiguration(provider: provider) { reply = ($0, $1) }
  guard let reply else { require(false, "missing completion"); return }
  assertResult(reply.0, reply.1)
}
removeProvider(reset()) { ok, message in
  require(ok && message.isEmpty, "provider deletion must succeed")
  require(legacy == ["other-ref"] && shared == legacy, "migrated legacy copy must also be deleted")
  require(trace == ["legacy:fixture-ref:false", "shared:fixture-ref:false"], "both copies use silent ordered removal")
}
removeProvider(reset([provider,other])) { ok, message in
  require(ok && message.isEmpty && trace.isEmpty && legacy == shared
      && legacy.contains(provider.keychainID), "shared provider binding must be preserved")
}
let stillBound = reset()
stillBound.profiles.append(unbound)
removeProvider(stillBound) { ok, message in
  require(ok && message.isEmpty && trace.isEmpty && legacy.contains(provider.keychainID),
          "remaining model binding must be preserved")
}
let failed = reset()
failed.saveOK = false
removeProvider(failed) { ok, message in
  require(!ok && message == "rejected" && trace.isEmpty && legacy == shared,
          "configuration failure must precede vault effects")
}
let cancelled = reset()
NSAlert.response = .cancel
var completed = false
cancelled.deleteConfiguration(provider: provider) { _, _ in completed = true }
require(!completed && trace.isEmpty && cancelled.providers.count == 1,
        "dismissed confirmation must leave configuration and credentials intact")
let incomplete = reset()
purgeFailure = true
removeProvider(incomplete) { ok, message in
  require(ok && !message.isEmpty && !legacy.contains(provider.keychainID) && shared.contains(provider.keychainID),
          "partial vault failure must surface after successful configuration removal")
}
let legacyOnly = reset()
group = nil
removeProvider(legacyOnly) { ok, message in
  require(ok && message.isEmpty && trace == ["legacy:fixture-ref:false"], "legacy-only client clears its exact item")
}
let standalone = reset([])
standalone.profiles = [unbound]
standalone.deleteConfiguration(model: unbound) { ok, message in
  require(ok && message.isEmpty && !legacy.contains(unbound.keychainID) && legacy == shared,
          "standalone model deletion must clear both copies")
}
print("PASS production config removal cleans both copies, protects shared references and reports failure")
'''
generated = out / 'provider-cleanup.swift'
generated.write_text(fixture + purge + '\nextension WorkspaceStore {\n' + remove + '}\n' + main)
binary = out / 'provider-cleanup'
subprocess.run(['swiftc', '-swift-version', '5', '-warnings-as-errors', str(generated), '-o', str(binary)], check=True)
subprocess.run([str(binary)], check=True)
