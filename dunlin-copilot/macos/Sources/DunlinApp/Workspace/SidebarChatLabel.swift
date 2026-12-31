import AppKit
import SwiftUI

struct SidebarChatLabel: View {
  let chat: Chat
  let project: String?
  let running: Bool
  let awaitingReview: Bool
  @Environment(\.accessibilityReduceMotion) private var reduceMotion
  @State private var hovering = false

  var body: some View {
    HStack(spacing: 6) {
      Text(chat.title).lineLimit(1)
      if awaitingReview {
        Image(systemName: "hand.raised.fill").foregroundStyle(.orange)
          .accessibilityLabel(appText("trajectory.waiting_confirmation_e47bea01c"))
      } else if running {
        Image(systemName: "arrow.trianglehead.2.clockwise.rotate.90").foregroundStyle(.secondary)
      }
    }
    .padding(.horizontal, 5).padding(.vertical, 3)
    .frame(maxWidth: .infinity, alignment: .leading)
    .background {
      RoundedRectangle(cornerRadius: 5).fill(Color.primary.opacity(hovering ? 0.09 : 0))
    }
    .contentShape(Rectangle())
    .background {
      ChatHoverAnchor(details: SidebarChatDetails(chat: chat, project: project)) { inside in
        guard hovering != inside else { return }
        withAnimation(reduceMotion ? nil : .easeOut(duration: 0.14)) { hovering = inside }
      }
    }
  }
}

private struct SidebarChatDetails: View, Equatable {
  let chat: Chat
  let project: String?

  var body: some View {
    VStack(alignment: .leading, spacing: 10) {
      Text(chat.title).font(.callout.weight(.semibold)).lineLimit(2)
      Grid(alignment: .leading, horizontalSpacing: 12, verticalSpacing: 6) {
        detail(appText("sidebar_chat_label.created_07ec86e0f"), chat.created.map {
          Date(timeIntervalSince1970: TimeInterval($0)).formatted(date: .abbreviated, time: .shortened)
        } ?? appText("application_grant_batch.unrecorded_7450cc5b1"))
        detail(appText("common.project"), project ?? (chat.project.isEmpty ? appText("sidebar_chat_label.unattributed_items_d52ef0c78") : appText("sidebar_chat_label.available_f35faa219")))
        detail(appText("sidebar_chat_label.contents_52daa71eb"), chat.workspace.isEmpty ? appText("sidebar_chat_label.unbound_directory_7d261f053") : chat.workspace)
        if !chat.workspace.isEmpty && chat.workspaceAvailable == false {
          detail(appText("sidebar_chat_label.directory_status_fbe1b7562"), appText("extensions.available_460b3574e"))
        }
      }.font(.caption)
    }
    .padding(14).frame(width: 316, alignment: .leading)
    .background(.regularMaterial, in: RoundedRectangle(cornerRadius: 10))
    .overlay(RoundedRectangle(cornerRadius: 10).strokeBorder(.primary.opacity(0.11)))
    .accessibilityElement(children: .contain)
    .accessibilityIdentifier("chat.hover.details")
  }

  private func detail(_ label: String, _ value: String) -> some View {
    GridRow(alignment: .firstTextBaseline) {
      Text(label).foregroundStyle(.secondary)
      Text(value).lineLimit(4).fixedSize(horizontal: false, vertical: true)
    }
  }
}

private struct ChatHoverAnchor: NSViewRepresentable {
  let details: SidebarChatDetails
  let onHover: (Bool) -> Void

  func makeNSView(context: Context) -> AnchorView { AnchorView() }

  func updateNSView(_ view: AnchorView, context: Context) {
    view.onHover = onHover
    if view.details != details {
      view.details = details
      view.refreshDetails()
    }
  }

  static func dismantleNSView(_ view: AnchorView, coordinator: ()) { view.detach() }

  final class AnchorView: NSView {
    var details: SidebarChatDetails?
    var onHover: ((Bool) -> Void)?
    private var tracking: NSTrackingArea?
    private var showWork: DispatchWorkItem?
    private var panel: NSPanel?
    private var windowObserver: NSObjectProtocol?

    // The tracking area observes the row while the SwiftUI button retains clicks
    // and the details panel remains passive.
    override func hitTest(_ point: NSPoint) -> NSView? { nil }

    override func updateTrackingAreas() {
      super.updateTrackingAreas()
      if let tracking { removeTrackingArea(tracking) }
      let area = NSTrackingArea(rect: .zero, options: [.mouseEnteredAndExited, .activeInKeyWindow, .inVisibleRect],
                               owner: self, userInfo: nil)
      tracking = area
      addTrackingArea(area)
    }

    override func viewDidMoveToWindow() {
      super.viewDidMoveToWindow()
      detach()
      if let window {
        windowObserver = NotificationCenter.default.addObserver(
          forName: NSWindow.didResignKeyNotification, object: window, queue: .main
        ) { [weak self] _ in
          MainActor.assumeIsolated { self?.finishHover() }
        }
      }
    }

    override func mouseEntered(with event: NSEvent) {
      onHover?(true)
      showWork?.cancel()
      let work = DispatchWorkItem { [weak self] in self?.show() }
      showWork = work
      DispatchQueue.main.asyncAfter(deadline: .now() + 0.45, execute: work)
    }

    override func mouseExited(with event: NSEvent) { finishHover() }

    private func finishHover() {
      onHover?(false)
      hide()
    }

    func detach() {
      if let windowObserver { NotificationCenter.default.removeObserver(windowObserver) }
      windowObserver = nil
      hide()
    }

    private func hide() {
      showWork?.cancel()
      showWork = nil
      if let panel {
        panel.parent?.removeChildWindow(panel)
        panel.orderOut(nil)
      }
      panel = nil
    }

    private func show() {
      showWork = nil
      guard panel == nil, let window, window.isKeyWindow, let details else { return }
      let screenPoint = NSEvent.mouseLocation
      let point = convert(window.convertPoint(fromScreen: screenPoint), from: nil)
      guard visibleRect.contains(point) else { finishHover(); return }
      let popup = NSPanel(contentRect: .zero, styleMask: [.borderless, .nonactivatingPanel],
                          backing: .buffered, defer: false)
      popup.isOpaque = false
      popup.backgroundColor = .clear
      popup.hasShadow = true
      popup.ignoresMouseEvents = true
      popup.appearance = window.effectiveAppearance
      popup.contentViewController = NSHostingController(rootView: details)
      panel = popup
      refreshDetails()
      window.addChildWindow(popup, ordered: .above)
      popup.orderFront(nil)
    }

    func refreshDetails() {
      guard let panel, let window, let details,
            let hosting = panel.contentViewController as? NSHostingController<SidebarChatDetails>,
            let screen = window.screen else { return }
      hosting.rootView = details
      let size = hosting.view.fittingSize
      let row = window.convertToScreen(convert(bounds, to: nil))
      let available = screen.visibleFrame.insetBy(dx: 8, dy: 8)
      let x = max(available.minX, min(row.maxX + 8, available.maxX - size.width))
      let y = max(available.minY, min(row.midY - size.height / 2, available.maxY - size.height))
      panel.setFrame(NSRect(origin: NSPoint(x: x, y: y), size: size), display: true)
    }
  }
}
