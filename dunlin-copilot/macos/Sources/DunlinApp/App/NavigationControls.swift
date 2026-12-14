import SwiftUI

/// A pure dismissal. The presenter owns cancellation rules and any keyboard shortcut.
struct SheetDismissButton: View {
  let title: LocalizedStringKey
  let dismiss: DismissAction

  init(_ title: LocalizedStringKey, dismiss: DismissAction) {
    self.title = title
    self.dismiss = dismiss
  }

  var body: some View {
    Button(title) { dismiss() }
  }
}
