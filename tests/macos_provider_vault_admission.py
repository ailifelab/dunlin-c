#!/usr/bin/env python3
"""Run the production Swift view condition and migration action with isolated boundaries."""
from pathlib import Path
import subprocess
import sys

root = Path(__file__).resolve().parents[1]
out = Path(sys.argv[1]).resolve()
source = Path(sys.argv[2]) if len(sys.argv) > 2 else root / "dunlin-copilot/macos/Sources/DunlinApp"
view = (source / "Providers/ProviderSettingsView.swift").read_text()
registry = (source / "Settings/ConfigRegistryStore.swift").read_text()
availability = registry[registry.index("  var managingConfigurationAvailable:"):
                        registry.index("  func providerInUse(")]
handler = view[view.index("  private var credentialMaintenancePending:"):
               view.index("  private var hasActiveCredentialDependents:")]
section = view[view.index('    if original.authentication == "bearer"'):
               view.index("      if commandCredentialAuthorized {")] + "    }\n"

fixture = r'''
import Foundation
import Security

struct Provider: Equatable {
  let id: String
  let name: String
  let keychainID: String
  var authentication: String? = "bearer"
  var credentialRevision: Int? = 1
}

final class Store {
  var identityEpoch = 1, configRevision = 1
  var busy = false, configSaving = false, checkingConnection = false
  var configurationReady = true, hasChatRuns = false, creatingChat = false
  var switchingModel = false, workspaceTransitioning = false, terminating = false
  var providers: [Provider] = []
''' + availability + r'''
}

final class AlertButton { var keyEquivalent = "" }
final class Window { var defaultButtonCell: Int? }
final class NSAlert {
  enum Response { case alertFirstButtonReturn, cancel }
  static var presented = 0
  static var response = Response.alertFirstButtonReturn
  static var duringModal: (() -> Void)?
  var messageText = "", informativeText = ""
  var buttons: [AlertButton] = [], window = Window()
  func addButton(withTitle: String) { buttons.append(AlertButton()) }
  func runModal() -> Response {
    Self.presented += 1
    Self.duringModal?()
    return Self.response
  }
}

enum Style { case caption, secondary }
struct Control {
  var action: (() -> Void)? = nil
  func disabled(_ disabled: Bool) -> Self { self }
  func font(_ style: Style) -> Self { self }
  func foregroundStyle(_ style: Style) -> Self { self }
  func accessibilityIdentifier(_ id: String) {
    controls.append(id)
    renderedAction = action
  }
}
func Button(_ title: String, action: @escaping () -> Void) -> Control { Control(action: action) }
func Text(_ title: String) -> Control { Control() }
var controls: [String] = []
var renderedAction: (() -> Void)?
var sharedScope = false, privateScope = false
var migratorResult = errSecSuccess
var sharedReferences: [String] = [], privateReferences: [String] = []

func canMigrateCredentialForCommand() -> Bool { sharedScope }
func canMigrateModelCredential() -> Bool { sharedScope || privateScope }
func migrateCredentialForCommand(_ reference: String) -> OSStatus {
  sharedReferences.append(reference)
  return sharedScope ? migratorResult : errSecMissingEntitlement
}
func migrateModelCredential(_ reference: String) -> OSStatus {
  privateReferences.append(reference)
  return canMigrateModelCredential() ? migratorResult : errSecMissingEntitlement
}

final class Editor {
  let store = Store()
  let ownerEpoch = 1
  let original: Provider
  var testing = false, credentialDeleted = false, commandCredentialAuthorized = false
  var credentialSave: UUID?, credentialRead: UUID?, credentialMigration: UUID?, credentialDeletion: UUID?
  let editorInstance = UUID()
  var error = ""

  init(_ original: Provider) {
    self.original = original
    store.providers = [original]
  }

  let control = "provider.key."
  var hasActiveCredentialDependents = false
  func ready() -> Bool {
    credentialRead == nil && credentialSave == nil && !testing && store.providers.contains(original)
  }
  func onMigrated() {}
  // 不访问真实凭据，只模拟配置队列的异步回执。
  func performCredentialMaintenance(_ action: @escaping (String) -> OSStatus, completion: @escaping (OSStatus?) -> Void) {
    let key = original.keychainID
    DispatchQueue.main.async { completion(action(key)) }
  }
  func invoke(shared: Bool) { authorizeCredentialMigration(shared: shared) }
  func settleMigration() {
    let deadline = Date().addingTimeInterval(5)
    while credentialMigration != nil && Date() < deadline {
      RunLoop.current.run(until: Date().addingTimeInterval(0.01))
    }
    precondition(credentialMigration == nil, "migration fixture did not settle")
  }
  func render() {
    controls.removeAll()
    renderedAction = nil
    // The production view is a struct. Bridge the class fixture's explicit capture.
    func authorizeCredentialMigration(shared: Bool) {
      self.authorizeCredentialMigration(shared: shared)
    }
''' + section + r'''
  }
''' + handler + r'''
}

func require(_ condition: Bool, _ label: String) {
  if !condition { print("FAIL " + label); exit(1) }
  print("PASS " + label)
}

let provider = Provider(id: "fixture", name: "Synthetic provider", keychainID: "fixture-ref")
let noScope = Editor(provider)
noScope.invoke(shared: true)
noScope.invoke(shared: false)
require(NSAlert.presented == 0 && sharedReferences.isEmpty && privateReferences.isEmpty,
        "no scope stops both actions before consent or migration")
noScope.render()
require(controls == ["provider.key.commandSharingUnavailable"] && renderedAction == nil,
        "no scope shows unavailable state")

privateScope = true
noScope.invoke(shared: true)
require(NSAlert.presented == 0 && sharedReferences.isEmpty && privateReferences.isEmpty,
        "private scope cannot authorize shared migration")
let anonymous = Editor(Provider(id: "none", name: "No auth", keychainID: "", authentication: "none"))
anonymous.render()
require(controls.isEmpty && renderedAction == nil, "no-auth provider shows neither action")

for shared in [false, true] {
  sharedScope = shared
  let label = shared ? "shared" : "private"
  let control = shared ? "provider.key.authorizeCommand" : "provider.key.migratePrivate"
  let bound = shared
    ? Provider(id: "auto", name: "Automatic", keychainID: "auto-ref", authentication: nil)
    : provider
  let editor = Editor(bound)
  let replacement = Provider(id: bound.id, name: bound.name, keychainID: "replacement-ref")
  NSAlert.presented = 0
  sharedReferences.removeAll()
  privateReferences.removeAll()
  migratorResult = errSecSuccess

  editor.render()
  require(controls == [control] && renderedAction != nil, "\(label) scope selects the correct action")
  let action = renderedAction!
  func attemptedOnlyBoundReference(_ count: Int) -> Bool {
    let expected = Array(repeating: bound.keychainID, count: count)
    return shared
      ? sharedReferences == expected && privateReferences.isEmpty
      : privateReferences == expected && sharedReferences.isEmpty
  }

  editor.store.workspaceTransitioning = true
  action()
  require(NSAlert.presented == 0 && attemptedOnlyBoundReference(0),
          "\(label) workspace transition blocks credential migration")
  editor.store.workspaceTransitioning = false
  editor.store.identityEpoch += 1
  action()
  require(NSAlert.presented == 0 && attemptedOnlyBoundReference(0),
          "\(label) stale editor stops before consent")
  editor.store.identityEpoch = editor.ownerEpoch

  NSAlert.response = .cancel
  action()
  require(NSAlert.presented == 1 && attemptedOnlyBoundReference(0), "\(label) cancel has no effect")

  NSAlert.response = .alertFirstButtonReturn
  NSAlert.duringModal = { editor.store.providers = [replacement] }
  action()
  require(NSAlert.presented == 2 && attemptedOnlyBoundReference(0),
          "\(label) changed credential blocks migration after consent")
  editor.store.providers = [bound]

  NSAlert.duringModal = { editor.store.identityEpoch += 1 }
  action()
  require(NSAlert.presented == 3 && attemptedOnlyBoundReference(0),
          "\(label) changed identity blocks migration after consent")
  editor.store.identityEpoch = editor.ownerEpoch
  NSAlert.duringModal = nil

  action()
  editor.store.providers = [replacement]
  editor.settleMigration()
  require(attemptedOnlyBoundReference(1) && !editor.commandCredentialAuthorized,
          "\(label) late completion cannot authorize a replacement credential")
  editor.store.providers = [bound]

  action()
  editor.settleMigration()
  require(NSAlert.presented == 5 && attemptedOnlyBoundReference(2)
          && editor.commandCredentialAuthorized && editor.error.isEmpty,
          "\(label) consent migrates the original reference to the selected vault")

  migratorResult = errSecDuplicateItem
  action()
  editor.settleMigration()
  require(attemptedOnlyBoundReference(3) && !editor.commandCredentialAuthorized && !editor.error.isEmpty,
          "\(label) conflict has no success indicator")
}
'''

swift = out / "provider-vault-admission.swift"
binary = out / "provider-vault-admission"
swift.write_text(fixture)
subprocess.run(["xcrun", "swiftc", "-warnings-as-errors", str(swift), "-o", str(binary)], check=True)
sys.exit(subprocess.run([str(binary)]).returncode)
