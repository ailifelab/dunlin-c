import AppKit
import CDesktop
import Security
import SwiftUI

// 浮窗仅归各自的锚点持有。退出等待只观察实际展示的应用浮窗，不碰系统控件或其他窗口。
@MainActor private final class WorkspacePopoverOwner: NSView, NSPopoverDelegate {
  static let owners = NSHashTable<WorkspacePopoverOwner>.weakObjects()
  private var popover: NSPopover?
  private var binding: Binding<Bool>?
  private var panel: AnyView?
  private var edge: NSRectEdge = .maxY
  private var pending = false

  var presented: NSPopover? {
    guard let popover, popover.isShown else { return nil }
    return popover
  }

  // 只提供定位，不改变按钮的点击、焦点或辅助功能。
  override func hitTest(_ point: NSPoint) -> NSView? { nil }

  func update(_ value: Binding<Bool>, panel: AnyView?, edge: Edge?) {
    binding = value
    self.panel = panel
    switch edge {
    case .bottom: self.edge = .minY
    case .leading: self.edge = .minX
    case .trailing: self.edge = .maxX
    default: self.edge = .maxY
    }
    schedule()
  }

  override func viewDidMoveToWindow() {
    super.viewDidMoveToWindow()
    schedule()
  }

  private func schedule() {
    guard !pending, panel != nil || popover != nil else { return }
    pending = true
    // 视图更新与窗口提交可能处在同一事务。合并本轮变化，只执行最后一个绑定状态。
    DispatchQueue.main.async { [weak self] in
      guard let self else { return }
      self.pending = false
      self.present()
    }
  }

  private func present() {
    guard let panel, binding?.wrappedValue == true, window != nil else {
      popover?.performClose(nil)
      return
    }
    if let popover {
      (popover.contentViewController as? NSHostingController<AnyView>)?.rootView = panel
      return
    }
    let menu = NSPopover.workspacePanel(panel, delegate: self)
    popover = menu
    Self.owners.add(self)
    menu.show(relativeTo: bounds, of: self, preferredEdge: edge)
    if !menu.isShown { dismiss(menu) }
  }

  func popoverDidClose(_ notification: Notification) {
    guard let closed = notification.object as? NSPopover else { return }
    dismiss(closed)
  }

  private func dismiss(_ closed: NSPopover) {
    guard closed === popover else { return }
    popover = nil
    panel = nil
    if binding?.wrappedValue == true { binding?.wrappedValue = false }
  }

  func detach() {
    binding = nil
    panel = nil
    guard let popover else { return }
    self.popover = nil
    popover.delegate = nil
    DispatchQueue.main.async { popover.performClose(nil) }
  }
}

extension NSPopover {
  static func workspacePanel(_ content: AnyView, delegate: NSPopoverDelegate) -> NSPopover {
    let menu = NSPopover()
    // 必须在展示前指定。等到 willShow 或收起时才修改，仍可能在提交阶段开启嵌套事务。
    menu.animates = false
    menu.behavior = .transient
    menu.delegate = delegate
    menu.contentViewController = NSHostingController(rootView: content)
    return menu
  }
}

private struct WorkspacePopover<Panel: View>: NSViewRepresentable {
  @EnvironmentObject var store: WorkspaceStore
  @Binding var isPresented: Bool
  let arrowEdge: Edge?
  let panel: () -> Panel

  func makeNSView(context: Context) -> WorkspacePopoverOwner {
    let anchor = WorkspacePopoverOwner(frame: .zero)
    anchor.setAccessibilityElement(false)
    return anchor
  }

  func updateNSView(_ view: WorkspacePopoverOwner, context: Context) {
    // 保留原视图的语言、设置目录和工作区环境。关闭时不调用内容生成器。
    let show = isPresented && !store.terminating
    let content = show ? AnyView(panel().environment(\.self, context.environment)
      .environmentObject(store).onExitCommand { isPresented = false }) : nil
    view.update($isPresented, panel: content, edge: arrowEdge)
  }

  static func dismantleNSView(_ view: WorkspacePopoverOwner, coordinator: ()) { view.detach() }
}

extension View {
  func workspacePopover<Panel: View>(
    isPresented: Binding<Bool>, arrowEdge: Edge? = nil,
    @ViewBuilder content: @escaping () -> Panel
  ) -> some View {
    background(WorkspacePopover(isPresented: isPresented, arrowEdge: arrowEdge, panel: content))
  }
}

@MainActor final class AppDelegate: NSObject, NSApplicationDelegate {
  static weak var store: WorkspaceStore?
  private var closingPopovers = Set<NSPopover>()
  private var finishQuit: ((Bool) -> Void)?

  // 在发布 terminating 之前登记已显示的自有浮窗，收到 didClose 后再答复应用退出请求。
  private func observePopoverClose() {
    closingPopovers = Set(WorkspacePopoverOwner.owners.allObjects.compactMap(\.presented))
    for popover in closingPopovers {
      NotificationCenter.default.addObserver(
        self, selector: #selector(popoverClosed(_:)), name: NSPopover.didCloseNotification, object: popover)
    }
  }

  @objc private func popoverClosed(_ event: Notification) {
    guard let popover = event.object as? NSPopover else { return }
    NotificationCenter.default.removeObserver(self, name: NSPopover.didCloseNotification, object: popover)
    closingPopovers.remove(popover)
    DispatchQueue.main.async { self.replyIfReady() }
  }

  private func replyIfReady(expired: Bool = false) {
    guard closingPopovers.isEmpty || expired, let finishQuit else { return }
    let closed = closingPopovers.isEmpty
    self.finishQuit = nil
    NotificationCenter.default.removeObserver(self, name: NSPopover.didCloseNotification, object: nil)
    closingPopovers.removeAll()
    finishQuit(closed)
  }

  func applicationShouldTerminate(_ sender: NSApplication) -> NSApplication.TerminateReply {
    guard let store = Self.store else { return .terminateNow }
    guard !store.terminating, !store.quittingChats else { return .terminateCancel }
    MainView.releaseToolButtonForQuit(in: sender.windows)
    if store.busy && !store.pauseChatsForQuit() {
      store.stop()
      let alert = NSAlert()
      alert.messageText = appText("app.stopping_task_8546356a9")
      alert.informativeText = appText("app.quit_again_after_35d9d93f9")
      alert.runModal()
      return .terminateCancel
    }
    Task { @MainActor in
      let deadline = ContinuousClock.now + .seconds(30)
      while store.busy && ContinuousClock.now < deadline {
        try? await Task.sleep(for: .milliseconds(100))
      }
      guard !store.busy else {
        store.cancelChatQuit()
        store.error = appText("app.task_still_being_1b42a560d")
        sender.reply(toApplicationShouldTerminate: false)
        return
      }
      store.draftSave?.cancel();if let id=store.selected {store.persistDraft(id)};store.saveSettings()
      self.observePopoverClose()
      store.preparePluginTermination {error in
        if let error {
          NotificationCenter.default.removeObserver(self, name: NSPopover.didCloseNotification, object: nil)
          self.closingPopovers.removeAll()
          let alert = NSAlert()
          alert.messageText = appText("app.available_time_9a1eb6426")
          alert.informativeText = error
          alert.runModal()
          store.cancelChatQuit()
          store.resumePluginHealthAfterQuitFailure()
          sender.reply(toApplicationShouldTerminate: false)
          return
        }
        store.draftQueue.async {
          DispatchQueue.main.async {
            // 通知丢失时撤销本次退出，不能永久悬挂或把超时当作关闭成功。
            let timeout = Task { @MainActor in
              do { try await Task.sleep(for: .seconds(5)) } catch { return }
              self.replyIfReady(expired: true)
            }
            self.finishQuit = { closed in
              timeout.cancel()
              if closed {
                store.stopInboundMCP()
              } else {
                store.cancelChatQuit()
                store.resumePluginHealthAfterQuitFailure()
              }
              sender.reply(toApplicationShouldTerminate: closed)
            }
            self.replyIfReady()
          }
        }
      }
    }
    return .terminateLater
  }
}
@main struct DunlinApp: App {
  @NSApplicationDelegateAdaptor(AppDelegate.self) var appDelegate
  @StateObject private var store = WorkspaceStore()
  private var initialWindowSize: CGSize {
    let visible = NSScreen.main?.visibleFrame.size ?? CGSize(width: 1360, height: 870)
    return CGSize(width: min(1360, visible.width), height: min(830, max(620, visible.height - 40)))
  }
  var body: some Scene {
    WindowGroup(id: "workspace") {
      Group {
        if store.guestLocked { GuestConversation() } else { MainView() }
      }.environmentObject(store).environment(\.locale, AppLanguage.shared.locale).disabled(store.terminating || store.quittingChats).onAppear {
        AppDelegate.store = store
        if ProcessInfo.processInfo.arguments.contains("--smoke-test") {
          DispatchQueue.main.asyncAfter(deadline: .now() + 1) { store.newChat() }
          DispatchQueue.main.asyncAfter(deadline: .now() + 3) {
            guard let window = NSApp.windows.first(where: { $0.isVisible }),
              let view = window.contentView,
              let rep = view.bitmapImageRepForCachingDisplay(in: view.bounds)
            else { exit(2) }
            view.cacheDisplay(in: view.bounds, to: rep)
            do {
              guard let data = rep.representation(using: .png, properties: [:]) else { exit(3) }
              try data.write(to: store.directory.appendingPathComponent("window.png"))
              print(
                "PASS native window and chat lifecycle; partial bitmap; chats=\(store.chats.count)")
              exit(store.chats.isEmpty ? 4 : 0)
            } catch { exit(5) }
          }
        }
      }
    }
    .defaultSize(width: initialWindowSize.width, height: initialWindowSize.height)
    Window(appText("app.call_3d5b23d1a"), id: "media-call") { if !store.guestLocked { MediaCallView().environmentObject(store).environment(\.locale, AppLanguage.shared.locale) } }.defaultSize(width:720,height:760)
    Settings {
      if store.guestLocked { GuestConversation().environmentObject(store).environment(\.locale, AppLanguage.shared.locale) }
      else { SettingsView().navigationTitle(appText("settings.title")).environmentObject(store).environment(\.locale, AppLanguage.shared.locale).disabled(store.terminating || store.quittingChats) }
    }.defaultSize(width:initialWindowSize.width,height:initialWindowSize.height)
  }

}
