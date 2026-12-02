import AppKit
import Foundation
import SwiftUI

@main struct NativeThemeFallbackCheck {
  @MainActor static func main() async throws {
    let arguments = ProcessInfo.processInfo.arguments
    guard arguments.count == 6, arguments[2] == "--data-dir" else {
      fatalError("Usage: native-theme-check MODE --data-dir DATA VALID_PACKAGE INVALID_PACKAGE")
    }
    let app = NSApplication.shared
    app.setActivationPolicy(.prohibited)
    app.finishLaunching()
    let store = WorkspaceStore()
    for _ in 0..<240 {
      if store.configurationReady && store.handle != nil { break }
      try await Task.sleep(for: .milliseconds(50))
    }
    precondition(store.configurationReady && store.handle != nil)

    func request<T: Decodable>(_ body: [String: Any], as type: T.Type) async -> WorkspaceReply<T> {
      await withCheckedContinuation { continuation in
        store.extensionRequest(body, as: type) { continuation.resume(returning: $0) }
      }
    }

    func refresh() async {
      store.refreshThemes()
      // This request is queued behind refreshThemes' inventory request.
      let reply = await request(["op": "extensions.themes"], as: [InstalledTheme].self)
      precondition(reply.ok)
    }

    func verifySavedTheme(_ theme: String) throws {
      let data = try Data(contentsOf: store.directory.appendingPathComponent("settings.json"))
      let saved = try JSONDecoder().decode(DesktopSettings.self, from: data)
      precondition(saved.theme == theme, "Unexpected saved theme: \(saved.theme)")
    }

    switch arguments[1] {
    case "light":
      await refresh()
      precondition(store.theme == "system" && store.installedThemes.isEmpty)
      let reply = await request(["op": "compat.status"], as: JSONValue.self)
      guard reply.ok, case .object(let fields) = reply.data, case .string("off") = fields["state"] else {
        fatalError("Optional compatibility environment should be off")
      }
      store.theme = "light"
      store.saveSettings()
      precondition(store.themeScheme == .light)
      try verifySavedTheme("light")
      print("PASS built-in light theme with optional compatibility off")
    case "dark":
      precondition(store.theme == "light" && store.themeScheme == .light)
      try verifySavedTheme("light")
      store.theme = "dark"
      store.saveSettings()
      precondition(store.themeScheme == .dark)
      try verifySavedTheme("dark")
      print("PASS light restored from disk and dark saved")
    case "install":
      await refresh()
      precondition(store.theme == "dark" && store.themeScheme == .dark)
      try verifySavedTheme("dark")
      let imported = await request(["op": "extensions.import", "path": arguments[4]], as: [ExtensionRow].self)
      precondition(imported.ok, imported.error ?? "Valid theme import failed")
      await refresh()
      guard let theme = store.installedThemes.first, store.installedThemes.count == 1 else {
        fatalError("Expected exactly one imported theme")
      }
      precondition(store.theme == "dark", "Import must preserve the current selection")
      store.theme = theme.id
      store.saveSettings()
      precondition(store.themeScheme == .light && store.themeHTMLPalette["background"] == "#FFFFFF")
      try verifySavedTheme(theme.id)

      let rejected = await request(["op": "extensions.import", "path": arguments[5]], as: [ExtensionRow].self)
      precondition(!rejected.ok && rejected.error == "unsafe_extension_directory")
      await refresh()
      precondition(store.installedThemes.map(\.id) == [theme.id] && store.theme == theme.id)
      try verifySavedTheme(theme.id)
      print("PASS dark restored; valid package applies; bad package rejected without changing the selection")
    case "remove":
      await refresh()
      guard let theme = store.installedThemes.first, store.theme == theme.id else {
        fatalError("Installed theme was not restored")
      }
      precondition(store.themeScheme == .light && store.themeHTMLPalette["accent"] == "#3955AA")
      try verifySavedTheme(theme.id)
      let listed = await request(["op": "extensions.list"], as: [ExtensionRow].self)
      guard let row = listed.data?.first(where: { $0.package == "owned-native-theme" }) else {
        fatalError("Missing imported package")
      }
      let removed = await request(["op": "extensions.uninstall", "source": row.source, "package": row.package],
                                  as: [ExtensionRow].self)
      precondition(removed.ok, removed.error ?? "Theme uninstall failed")
      // Simulate exit after the package transaction, before Swift refreshes its selection.
      try verifySavedTheme(theme.id)
      print("PASS cold reopen preserves installed theme; package removed with saved selection still present")
    case "fallback":
      await refresh()
      precondition(store.installedThemes.isEmpty && store.themeScheme == nil && store.themeHTMLPalette.isEmpty)
      guard store.theme == "system" else {
        print("FAIL empty catalog uses system colors but keeps stale selection: \(store.theme)")
        exit(1)
      }
      try verifySavedTheme("system")
      print("PASS first successful empty inventory repairs the orphaned selection in memory and on disk")
    case "reinstall":
      precondition(store.theme == "system")
      try verifySavedTheme("system")
      let imported = await request(["op": "extensions.import", "path": arguments[4]], as: [ExtensionRow].self)
      precondition(imported.ok, imported.error ?? "Theme reinstall failed")
      await refresh()
      precondition(store.installedThemes.count == 1 && store.theme == "system" && store.themeScheme == nil)
      try verifySavedTheme("system")
      print("PASS reinstall offers the package without reactivating the previous selection")
    default:
      fatalError("Unknown test phase")
    }
  }
}
