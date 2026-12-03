import AppKit
import Foundation

@main struct CatalogThemeWithdrawalCheck {
  @MainActor static func main() async throws {
    let args = ProcessInfo.processInfo.arguments
    precondition(args.count == 5 && args[1] == "--data-dir")
    let fixture = URL(fileURLWithPath: args[3], isDirectory: true)
    let malformed = args[4] == "malformed"
    let undecodable = args[4] == "undecodable"
    func file(_ name: String) throws -> String {
      try String(contentsOf: fixture.appendingPathComponent(name), encoding: .utf8)
    }
    func check(_ condition: Bool, _ message: String) {
      if !condition {
        print("FAIL " + message)
        exit(1)
      }
    }

    let app = NSApplication.shared
    app.setActivationPolicy(.prohibited)
    app.finishLaunching()
    let store = WorkspaceStore()
    for _ in 0..<240 {
      if store.configurationReady && store.handle != nil { break }
      try await Task.sleep(for: .milliseconds(50))
    }
    check(store.configurationReady && store.handle != nil, "isolated workspace did not open")

    func catalog<T: Decodable>(_ body: [String: Any], as type: T.Type) async -> WorkspaceReply<T> {
      await withCheckedContinuation { continuation in
        store.catalogRequest(body, as: type) { continuation.resume(returning: $0) }
      }
    }
    func extensionCall<T: Decodable>(_ body: [String: Any], as type: T.Type) async -> WorkspaceReply<T> {
      await withCheckedContinuation { continuation in
        store.extensionRequest(body, as: type) { continuation.resume(returning: $0) }
      }
    }
    func savedTheme() throws -> String {
      let data = try Data(contentsOf: store.directory.appendingPathComponent("settings.json"))
      return try JSONDecoder().decode(DesktopSettings.self, from: data).theme
    }

    var response = await catalog(["op": "catalog.add", "id": "owned", "title": "Owned fixture",
                                  "url": "https://catalog.invalid/index", "publicKey": try file("public-key")],
                                 as: [CatalogSource].self)
    check(response.ok, "could not add fixture: \(response.error ?? "")")
    response = await catalog(["op": "catalog.verify", "id": "owned", "envelope": try file("initial.json")],
                             as: [CatalogSource].self)
    check(response.ok && response.data?.first?.revision == 1, "initial signed revision failed")
    let install = await catalog(["op": "catalog.install", "source": "owned", "package": "owned-theme",
                                 "version": "1.0.0", "archive": try file("archive.json")], as: JSONValue.self)
    check(install.ok, "offline theme install failed: \(install.error ?? "")")
    let binding = await extensionCall(["op": "extensions.bind", "source": "catalog:owned",
                                       "package": "owned-theme", "version": "1.0.0", "enabled": true],
                                      as: JSONValue.self)
    check(binding.ok, "theme admission failed: \(binding.error ?? "")")
    store.refreshThemes()
    _ = await extensionCall(["op": "extensions.themes"], as: [InstalledTheme].self)
    guard let theme = store.installedThemes.first else { fatalError("missing fixture theme") }
    store.theme = theme.id
    store.saveSettings()
    check(store.themeHTMLPalette["accent"] == "#4960A2", "fixture palette was not active")

    let rejected = await catalog(["op": "catalog.verify", "id": "owned", "envelope": try file("bad-signature.json")],
                                 as: [CatalogSource].self)
    let afterRejection = await extensionCall(["op": "extensions.themes"], as: [InstalledTheme].self)
    check(!rejected.ok && rejected.error == "invalid_signature_or_envelope" &&
          afterRejection.data?.map(\.id) == [theme.id] && store.theme == theme.id,
          "invalid signature changed theme admission or selection")
    check(try savedTheme() == theme.id, "invalid signature changed saved selection")

    let revision = try file(malformed ? "malformed.json" : "valid.json")
    let withdrawal = ["op": "catalog.verify", "id": "owned", "envelope": revision]
    if undecodable {
      // Deliberately expect the wrong result type to exercise the status-only path.
      let badProjection = await catalog(withdrawal, as: CatalogConfiguration.self)
      check(!badProjection.ok, "incompatible result type unexpectedly decoded")
    } else {
      response = await catalog(withdrawal, as: [CatalogSource].self)
    }
    let inventory = await extensionCall(["op": "extensions.themes"], as: [InstalledTheme].self)
    check(inventory.ok && inventory.data?.isEmpty == true, "withdrawal did not commit in C")
    let saved = try savedTheme()
    print("Withdrawal committed; saved=\(saved), active accent=\(store.themeHTMLPalette["accent"] ?? "none")")
    check(store.theme == "system" && store.themeHTMLPalette.isEmpty && saved == "system",
          "native palette or saved selection survived committed withdrawal")
    if undecodable {
      response = await catalog(["op": "catalog.list"], as: [CatalogSource].self)
    }
    check(response.ok && response.data?.first?.revision == 2, "native catalog did not accept the new revision")
    let row = response.data?.first?.entries.first
    check(row?.versions.first?.reason == "version_withdrawn", "native catalog did not show withdrawal")
    check(row?.description == (malformed ? nil : "Fixture theme"), "unexpected display metadata")
    print("PASS \(args[4]) catalog withdrew active theme and persisted system appearance")
  }
}
