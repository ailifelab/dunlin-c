import AppKit
import SwiftUI

@main struct NativeHandoffFixture {
  @MainActor static func main() {
    let app = NSApplication.shared
    app.setActivationPolicy(.regular)
    app.finishLaunching()
    let store = WorkspaceStore()
    let view = MainView().environmentObject(store)
    let window = NSWindow(contentViewController: NSHostingController(rootView: view))
    window.title = "Dunlin Native Handoff Fixture"
    window.setContentSize(NSSize(width: 1060, height: 660))
    window.makeKeyAndOrderFront(nil)
    withExtendedLifetime(window) { app.run() }
  }
}
