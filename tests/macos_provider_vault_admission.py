#!/usr/bin/env python3
"""Run the production Swift view condition and migration action with isolated boundaries."""
from pathlib import Path
import subprocess
import sys

root = Path(__file__).resolve().parents[1]
out = Path(sys.argv[1]).resolve()
source = Path(sys.argv[2]) if len(sys.argv) > 2 else root / "dunlin-copilot/macos/Sources/DunlinApp"
view = (source / "Providers/ProviderSettingsView.swift").read_text()
handler = view[view.index("  private var credentialMaintenancePending:"):
               view.index("  private var hasActiveCredentialDependents:")]
section = view[view.index('              if original.authentication == "bearer"'):
               view.index("              if commandCredentialAuthorized {")]

fixture = r'''
import Foundation
import Security

struct Provider {
  let id: String
  let name: String
  let keychainID: String
  var authentication: String? = "bearer"
  var credentialRevision: Int? = 1
}

final class Store {
  var identityEpoch = 1
  var busy = false, configSaving = false, checkingConnection = false
  var providers: [Provider] = []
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
  func disabled(_ disabled: Bool) -> Self { self }
  func font(_ style: Style) -> Self { self }
  func foregroundStyle(_ style: Style) -> Self { self }
  func accessibilityIdentifier(_ id: String) { controls.append(id) }
}
func Button(_ title: String, action: () -> Void) -> Control { Control() }
func Text(_ title: String) -> Control { Control() }
var controls: [String] = []
var entitled = false
var migratorResult = errSecSuccess
var attemptedReferences: [String] = []

func canMigrateCredentialForCommand() -> Bool { entitled }
func migrateCredentialForCommand(_ reference: String) -> OSStatus {
  attemptedReferences.append(reference)
  return entitled ? migratorResult : errSecMissingEntitlement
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

  func invoke() { authorizeCommandCredential() }
  func settleMigration() {
    let deadline = Date().addingTimeInterval(5)
    while credentialMigration != nil && Date() < deadline {
      RunLoop.current.run(until: Date().addingTimeInterval(0.01))
    }
    precondition(credentialMigration == nil, "migration fixture did not settle")
  }
  func render() {
''' + section + r'''
  }
''' + handler + r'''
}

func require(_ condition: Bool, _ label: String) {
  if !condition { print("FAIL " + label); exit(1) }
  print("PASS " + label)
}

let provider = Provider(id: "fixture", name: "Synthetic provider", keychainID: "fixture-ref")
let editor = Editor(provider)
editor.invoke()
require(NSAlert.presented == 0 && attemptedReferences.isEmpty,
        "missing grant stops before consent and migration")
editor.render()
require(controls == ["provider.key.commandSharingUnavailable"], "missing grant shows unavailable state")

entitled = true
controls = []
editor.render()
require(controls == ["provider.key.authorizeCommand"], "host grant shows migration action")
let automatic = Editor(Provider(id: "auto", name: "Automatic", keychainID: "auto-ref", authentication: nil))
controls = []
automatic.render()
require(controls == ["provider.key.authorizeCommand"], "bound automatic authentication stays eligible")
let anonymous = Editor(Provider(id: "none", name: "No auth", keychainID: "", authentication: "none"))
controls = []
anonymous.render()
require(controls.isEmpty, "no-auth provider shows neither control")

NSAlert.response = .cancel
editor.invoke()
require(NSAlert.presented == 1 && attemptedReferences.isEmpty, "cancel has no effect")

NSAlert.response = .alertFirstButtonReturn
NSAlert.duringModal = {
  editor.store.providers = [Provider(id: provider.id, name: provider.name, keychainID: "replacement-ref")]
}
editor.invoke()
require(NSAlert.presented == 2 && attemptedReferences.isEmpty, "changed credential blocks migration")
editor.store.providers = [provider]
NSAlert.duringModal = { editor.store.identityEpoch += 1 }
editor.invoke()
require(NSAlert.presented == 3 && attemptedReferences.isEmpty, "changed identity blocks migration")
editor.store.identityEpoch = editor.ownerEpoch
NSAlert.duringModal = nil
editor.invoke()
editor.settleMigration()
require(NSAlert.presented == 4 && attemptedReferences == [provider.keychainID]
        && editor.commandCredentialAuthorized && editor.error.isEmpty, "consent migrates the original reference")

migratorResult = errSecDuplicateItem
editor.invoke()
editor.settleMigration()
require(!editor.commandCredentialAuthorized && !editor.error.isEmpty, "conflict has no success indicator")
'''

swift = out / "provider-vault-admission.swift"
binary = out / "provider-vault-admission"
swift.write_text(fixture)
subprocess.run(["xcrun", "swiftc", "-warnings-as-errors", str(swift), "-o", str(binary)], check=True)
sys.exit(subprocess.run([str(binary)]).returncode)
