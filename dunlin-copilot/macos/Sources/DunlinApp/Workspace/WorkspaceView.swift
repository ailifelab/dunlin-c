import AppKit
import SwiftUI

extension View {
  // 仅用于可合并的展示快照。把任务的生命周期限定在无交互的背景内，避免同帧多次变更
  // 对外层控件触发重入，也不会随快照销毁正在输入、呈现浮窗或接受审批的控件。
  func workspaceSnapshot<Key: Hashable>(_ key: Key, refresh: @escaping @MainActor () -> Void) -> some View {
    background {
      Color.clear.frame(width: 0, height: 0)
        .accessibilityHidden(true).allowsHitTesting(false)
        .task { @MainActor in
          await Task.yield()
          guard !Task.isCancelled else { return }
          refresh()
        }
        .id(key)
    }
  }
}

private struct ChatScrollGeometry: Equatable {
  let contentHeight: CGFloat
  let viewportHeight: CGFloat
  let nearTail: Bool
}

// 跟踪布局变化时不保存消息或工具回执，避免串流期间反复复制整段历史。
private struct ChatScrollTarget: Equatable {
  let epoch: Int64
  let chat: String?
  let sequence: Int?
  let anchor: String?
  let count: Int
  let lastID: String?
}

@MainActor @Observable
private final class ChatScrollCoordinator {
  private(set) var showsLatest = false
  @ObservationIgnored private var target: ChatScrollTarget?
  private enum Mode { case latest, returning, jump, dragging, settling, manual }
  @ObservationIgnored private var mode = Mode.latest
  @ObservationIgnored private var nearTail = true
  // 显式回到底部后，惰性列表还可能补算旧行的高度。只跟随本次定位，
  // 下一次手势、搜索或切换会话必须解除，不能用旧位置抢走用户正在读的内容。
  @ObservationIgnored private(set) var pinLatest = false
  @ObservationIgnored private var pending: (() -> Void)?
  @ObservationIgnored private var scheduled: Task<Void, Never>?
  @ObservationIgnored private(set) var interaction = 0
  var readingHistory: Bool { mode == .manual && !nearTail }
  private var following: Bool { mode == .latest || mode == .returning }

  // 代理滚动会同步触发布局。离开本轮几何回调后再执行，持续输出也不能推迟已安排的刷新。
  private func enqueue(_ move: (() -> Void)? = nil) {
    if let move { pending = move }
    guard scheduled == nil else { return }
    scheduled = Task { @MainActor [weak self] in
      do { try await Task.sleep(for: .milliseconds(17)) } catch { return }
      guard let self, !Task.isCancelled else { return }
      scheduled = nil
      let action = pending
      pending = nil
      // 手势结束和最终位置的回调顺序不固定，等两者到齐再决定是否继续跟随。
      if mode == .settling { mode = nearTail && target?.sequence == nil ? .latest : .manual }
      // 代理收到请求时，惰性列表可能还在重新估高。由实际视口确认到底后再收起按钮。
      if mode == .returning && nearTail { mode = .latest }
      let visible = mode != .latest && !nearTail
      if showsLatest != visible { showsLatest = visible }
      action?()
    }
  }

  func present(_ next: ChatScrollTarget, move: @escaping () -> Void) {
    let changed = target?.epoch != next.epoch || target?.chat != next.chat
    let jump = target?.sequence != next.sequence
    target = next
    if changed || jump {
      pending = nil
      // 点击回到最新也会清空搜索定位，同一会话的这次更新不能提前结束等待。
      if changed || next.sequence != nil || mode != .returning {
        pinLatest = false
        mode = next.sequence == nil ? .latest : .jump
      }
    }
    if following || mode == .jump { enqueue(move) }
  }

  func geometry(near: Bool, resized: Bool, move: @escaping () -> Void) {
    let changed = nearTail != near
    nearTail = near
    if following && !near && (resized || (pinLatest && changed)) {
      if pinLatest { mode = .returning }
      enqueue(move)
    } else if changed && mode != .latest {
      enqueue()
    }
  }

  func beginInteraction() {
    interaction &+= 1
    pinLatest = false
    pending = nil
    mode = .dragging
    enqueue()
  }

  func endInteraction() {
    guard mode == .dragging else { return }
    mode = .settling
    enqueue()
  }

  func latest(_ move: @escaping () -> Void) {
    pinLatest = true
    mode = .returning
    enqueue(move)
  }

  func disappear() {
    scheduled?.cancel()
    scheduled = nil
    pending = nil
    target = nil
    mode = .latest
    pinLatest = false
    nearTail = true
    showsLatest = false
  }
}

// 只弱引用惰性列表仍挂载的行。滚动快照保留可见消息标识与相对位置，
// 不持有历史内容、视图或网页进程。
@MainActor
private final class ChatRowRegistry {
  let views = NSHashTable<ChatRowMarker.Anchor>.weakObjects()
  weak var monitor: ChatViewport.Monitor?
}

private struct ChatRowMarker: NSViewRepresentable {
  let registry: ChatRowRegistry
  let id: String
  @Binding var nearby: Bool

  final class Anchor: NSView {
    var message = ""
    var nearby: Binding<Bool>?
    weak var registry: ChatRowRegistry?
    private var loading: Task<Void, Never>?
    override func hitTest(_ point: NSPoint) -> NSView? { nil }
    override func viewDidMoveToWindow() {
      super.viewDidMoveToWindow()
      if window == nil { cancelLoading() }
      registry?.monitor?.schedule()
    }
    func cancelLoading() {
      loading?.cancel()
      loading = nil
    }
    func prefetch(_ needed: Bool) {
      if !needed {
        cancelLoading()
        if nearby?.wrappedValue == true { nearby?.wrappedValue = false }
        return
      }
      guard nearby?.wrappedValue == false, loading == nil else { return }
      // 高速上翻时惰性列表会短暂经过许多行。只为在预取范围内停留的行创建网页。
      loading = Task { @MainActor [weak self] in
        do { try await Task.sleep(for: .milliseconds(65)) } catch { return }
        guard let self, !Task.isCancelled else { return }
        loading = nil
        if window != nil { nearby?.wrappedValue = true }
      }
    }
  }
  func makeNSView(context: Context) -> Anchor { Anchor() }
  func updateNSView(_ view: Anchor, context: Context) {
    if view.registry !== registry || view.message != id {
      view.cancelLoading()
      view.registry?.views.remove(view)
      view.registry = registry
      view.message = id
      registry.views.add(view)
      registry.monitor?.schedule()
    }
    view.nearby = $nearby
  }
  static func dismantleNSView(_ view: Anchor, coordinator: ()) {
    view.cancelLoading()
    view.registry?.views.remove(view)
    view.registry = nil
    view.nearby = nil
  }
}

// 富文本与历史分段可在一次布局中多次改变文档尺寸。只在本轮布局结束后读取
// 当前聊天自己的视口，不在 SwiftUI 的几何回调中读写滚动位置。
private struct ChatViewport: NSViewRepresentable {
  let scroll: ChatScrollCoordinator
  let target: ChatScrollTarget
  let move: (String?) -> Void
  let rows: ChatRowRegistry
  let visible: Bool

  func makeNSView(context: Context) -> Monitor { Monitor() }
  func updateNSView(_ view: Monitor, context: Context) { view.update(self) }
  static func dismantleNSView(_ view: Monitor, coordinator: ()) { view.detach() }

  final class Monitor: NSView {
    private weak var clip: NSClipView?
    private weak var document: NSView?
    private var snapshot: ChatViewport?
    private var lastTarget: ChatScrollTarget?
    private var previous: ChatScrollGeometry?
    private var queued = false
    private var positions: [String: CGFloat] = [:]
    private var restoring: (interaction: Int, remaining: Int)?
    private var restoreUntil = ContinuousClock.now

    override func hitTest(_ point: NSPoint) -> NSView? { nil }

    override func viewDidMoveToWindow() {
      super.viewDidMoveToWindow()
      if window == nil { unbind() } else { schedule() }
    }

    override func viewDidMoveToSuperview() {
      super.viewDidMoveToSuperview()
      schedule()
    }

    func update(_ value: ChatViewport) {
      let changed = snapshot?.target.chat != value.target.chat || snapshot?.target.epoch != value.target.epoch ||
        snapshot?.target.sequence != value.target.sequence
      if changed {
        positions.removeAll()
        restoring = nil
      } else if snapshot?.visible == true && !value.visible {
        restoring = value.scroll.readingHistory && !positions.isEmpty ? (value.scroll.interaction, 4) : nil
      } else if snapshot?.visible == false && value.visible {
        // 首次回调常常仍是切页前的行高。继续观察布局通知，覆盖后续的惰性估高，
        // 不延迟页面展示，不用定时器反复滚动，也不长期锁定用户的位置。
        restoreUntil = .now + .milliseconds(500)
      }
      let switched = snapshot?.visible != value.visible
      snapshot = value
      value.rows.monitor = self
      if switched || lastTarget != value.target || clip == nil || document == nil { schedule() }
    }

    func detach() {
      if snapshot?.rows.monitor === self { snapshot?.rows.monitor = nil }
      snapshot = nil
      positions.removeAll()
      restoring = nil
      unbind()
    }

    private func unbind() {
      let center = NotificationCenter.default
      if let clip { center.removeObserver(self, name: NSView.boundsDidChangeNotification, object: clip) }
      if let document { center.removeObserver(self, name: NSView.frameDidChangeNotification, object: document) }
      clip = nil
      document = nil
      lastTarget = nil
      previous = nil
    }

    @objc private func changed(_ notification: Notification) { schedule() }

    func schedule() {
      guard !queued else { return }
      queued = true
      DispatchQueue.main.async { [weak self] in
        self?.queued = false
        self?.measure()
      }
    }

    // 页面隐藏时惰性列表会重新估高，单纯保存总滚动距离不能保住正在读的那一行。
    // 只在返回同一会话后校正，新的手势、搜索定位或跟随最新都优先于旧位置。
    private func measureRows(_ state: ChatViewport, in view: NSScrollView) {
      guard state.visible else { return }
      let clip = view.contentView
      let bounds = clip.bounds
      let prefetch = bounds.insetBy(dx: 0, dy: -bounds.height)
      var offsets: [String: CGFloat] = [:]
      var visible: [String: CGFloat] = [:]
      for row in state.rows.views.allObjects where row.window === window && row.enclosingScrollView === view {
        let box = row.convert(row.bounds, to: clip)
        guard !box.isEmpty else { continue }
        row.prefetch(prefetch.intersects(box))
        offsets[row.message] = box.minY - bounds.minY
        if bounds.intersects(box) { visible[row.message] = box.minY - bounds.minY }
      }
      if let intent = restoring, intent.remaining > 0, state.scroll.readingHistory,
         intent.interaction == state.scroll.interaction, ContinuousClock.now < restoreUntil {
        guard let anchor = positions.filter({ offsets[$0.key] != nil }).min(by: { abs($0.value) < abs($1.value) }),
              let now = offsets[anchor.key] else { return }
        let drift = now - anchor.value
        if abs(drift) > 0.5 {
          restoring = (intent.interaction, intent.remaining - 1)
          let proposed = bounds.offsetBy(dx: 0, dy: drift)
          clip.scroll(to: clip.constrainBoundsRect(proposed).origin)
          view.reflectScrolledClipView(clip)
          schedule()
        }
        return
      }
      restoring = nil
      positions = visible
    }

    private func measure() {
      guard window != nil, let snapshot, let view = enclosingScrollView,
            let content = view.documentView else { return }
      if clip !== view.contentView || document !== content {
        unbind()
        clip = view.contentView
        document = content
        let center = NotificationCenter.default
        center.addObserver(self, selector: #selector(changed(_:)), name: NSView.boundsDidChangeNotification, object: view.contentView)
        center.addObserver(self, selector: #selector(changed(_:)), name: NSView.frameDidChangeNotification, object: content)
      }
      let target = snapshot.target
      let move = snapshot.move
      if lastTarget != target {
        lastTarget = target
        snapshot.scroll.present(target) { move(target.anchor) }
      }
      measureRows(snapshot, in: view)
      func tailGap(_ rect: NSRect) -> CGFloat {
        content.isFlipped ? content.bounds.maxY - rect.maxY : rect.minY - content.bounds.minY
      }
      var rect = view.documentVisibleRect
      let distance = tailGap(rect)
      // scrollTo 已抵达按估高计算的末尾后，网页和惰性行还会改变文档高度。
      // 在布局通知返回后按真实裁剪区补偿这段差值，避免等待下一次代理滚动。
      // 手动翻页仍走上面的消息锚点恢复，初次定位仍由 SwiftUI 负责。
      if snapshot.visible, snapshot.scroll.pinLatest, let prior = previous,
         prior.contentHeight != content.bounds.height, distance > 24, rect.height > 0 {
        let clip = view.contentView
        let dy = content.isFlipped ? distance : -distance
        let end = content.convert(rect.offsetBy(dx: 0, dy: dy), to: clip)
        var proposed = clip.bounds
        proposed.origin.y = end.minY
        let origin = clip.constrainBoundsRect(proposed).origin
        if abs(origin.y - clip.bounds.minY) > 0.5 {
          clip.scroll(to: origin)
          view.reflectScrolledClipView(clip)
          rect = view.documentVisibleRect
          schedule()
        }
      }
      let current = ChatScrollGeometry(contentHeight: content.bounds.height, viewportHeight: rect.height,
                                       nearTail: tailGap(rect) <= 24)
      guard previous != current else { return }
      let resized = previous?.contentHeight != current.contentHeight || previous?.viewportHeight != current.viewportHeight
      previous = current
      snapshot.scroll.geometry(near: current.nearTail, resized: resized) { move(nil) }
    }
  }
}

// 旧消息高度相差很大时，惰性列表可能把滚动终点估算到最后一条消息之外。
// 最新问答与尾部锚点同步布局。旧记录仍按需创建，每条消息和其回执占一个列表项。
private struct ChatHistoryRows<Row: View>: View {
  let messages: [Message]
  let registry: ChatRowRegistry
  @ViewBuilder let row: (Message) -> Row

  var body: some View {
    let recent = messages.suffix(2)
    if messages.count > recent.count {
      LazyVStack(alignment: .leading, spacing: 16) {
        ForEach(messages.dropLast(recent.count)) { message in
          OlderRow(registry: registry, id: message.id, content: row(message))
        }
      }
    }
    ForEach(recent) { message in
      VStack(alignment: .leading, spacing: 16) { row(message) }
    }
  }

  private struct OlderRow: View {
    let registry: ChatRowRegistry
    let id: String
    let content: Row
    @State private var nearby = false
    var body: some View {
      VStack(alignment: .leading, spacing: 16) { content }
        .environment(\.chatHTMLActive, nearby)
        .background { ChatRowMarker(registry: registry, id: id, nearby: $nearby) }
    }
  }
}

// 大目录在首次 endUpdates 时同时创建全部行，会让 AppKit 在估算总高度时重入行高缓存。
// 先建立固定入口，首轮布局返回后再展示目录。折叠只影响显示，不裁掉会话数据。
private struct WorkspaceSidebarList<Commands: View, Catalog: View>: View {
  @Binding var selection: SidebarItem?
  @ViewBuilder let commands: () -> Commands
  @ViewBuilder let catalog: () -> Catalog
  @State private var mounted = false

  var body: some View {
    List(selection: $selection) {
      commands()
      if mounted { catalog() }
    }
    .onAppear {
      guard !mounted else { return }
      DispatchQueue.main.async { mounted = true }
    }
  }
}

// 同一会话可能同时出现在置顶区和项目下，选择标记只能指向一行。
private enum SidebarItem: Hashable {
  case pinned(String), chat(String), project(String), plugin(String)
}

// 分段按钮在无障碍点击期间会嵌套运行同一默认事件循环。主队列的异步块仍可能
// 在按钮处理点击时替换页面。等发起选择的事件返回，再提交最后一次选中的页面。
@MainActor
private final class ConversationPageTransition {
  private var observer: CFRunLoopObserver?
  private var depth = 0
  private var pending: (() -> Void)?

  func schedule(_ change: @escaping () -> Void) {
    pending = change
    guard observer == nil else { return }
    let loop = CFRunLoopGetMain()
    let events: CFRunLoopActivity = [.entry, .beforeWaiting, .beforeSources, .exit]
    let inside = CFRunLoopCopyCurrentMode(loop) != nil
    depth = 0
    let token = CFRunLoopObserverCreateWithHandler(nil, events.rawValue, true, 0) { [weak self] token, event in
      guard let self else { CFRunLoopObserverInvalidate(token); return }
      MainActor.assumeIsolated {
        if inside && event == .entry {
          self.depth += 1
        } else if self.depth > 0 {
          if event == .exit { self.depth -= 1 }
        } else {
          let apply = self.pending
          self.cancel()
          apply?()
        }
      }
    }
    observer = token
    CFRunLoopAddObserver(loop, token, .commonModes)
    CFRunLoopWakeUp(loop)
  }

  func cancel() {
    if let observer { CFRunLoopObserverInvalidate(observer) }
    observer = nil
    pending = nil
    depth = 0
  }
}

// 原生分段按钮要在动作返回时就能读到新选项。只在这个视图内同步选中状态，
// 不让草稿、侧栏或进度引起的工作区刷新把旧页写回仍在响应点击的控件。
private struct ConversationPagePicker: View {
  @Binding var selection: String?
  @State private var selected: String?

  init(selection: Binding<String?>) {
    _selection = selection
    _selected = State(initialValue: selection.wrappedValue)
  }

  private var pages: some View {
    let control = Binding<String?>(get: { selected }, set: { page in
      selected = page
      selection = page
    })
    return Picker(appText("workspace.chat_view_0e0c9b49c"), selection: control) {
      Text(appText("common.chat")).tag("chat").help(appText("common.chat")).accessibilityIdentifier("conversation.chat")
      Text(appText("settings.activity")).tag("trajectory").help(appText("settings.activity")).accessibilityIdentifier("trajectory.open")
      Text(appText("media_views.phone_records_58a32667a")).tag("calls").help(appText("media_views.phone_records_58a32667a")).accessibilityIdentifier("conversation.calls")
    }
    .labelsHidden()
  }

  var body: some View {
    pages
      .pickerStyle(.segmented)
      .fixedSize(horizontal: true, vertical: false)
      // 辅助功能使用同一选择器的原生横向单选语义，避开分段单元模拟鼠标按压时
      // 启动的嵌套事件循环。鼠标、键盘和旁白共用选项、标题、选中状态与切页动作。
      .accessibilityRepresentation {
        pages.pickerStyle(.radioGroup).horizontalRadioGroupLayout()
          .accessibilityIdentifier("conversation.page")
      }
      .accessibilityIdentifier("conversation.page")
    .onChange(of: selection) { _, value in
      if selected != value { selected = value }
    }
  }
}

// 系统下拉菜单的玻璃窗不能成为键窗口。保留菜单按钮的键盘与辅助功能入口，
// 由锚定浮窗展示选项，避免打开菜单时把焦点转到系统的装饰窗口。
private struct ComposerToolsAnchor: NSViewRepresentable {
  let compact: Bool
  let chat: String?
  let epoch: Int64
  let terminating: Bool
  let panel: (ComposerToolsScope) -> AnyView

  final class Anchor: NSButton, NSPopoverDelegate {
    private var settings: ComposerToolsAnchor?
    private var popup: NSPopover?
    private var scope: ComposerToolsScope?
    private var choice: (() -> Void)?

    func configure(_ settings: ComposerToolsAnchor?) {
      self.settings = settings
      guard let current = scope else { return }
      guard let settings, !settings.terminating, settings.chat == current.chat,
            settings.epoch == current.epoch else { cancel(); return }
      let host = popup?.contentViewController as? NSHostingController<AnyView>
      host?.rootView = settings.panel(current)
    }

    @objc func showTools() {
      guard popup == nil else { cancel(); return }
      guard let settings, !settings.terminating, isEnabled, window != nil else { return }
      let current = ComposerToolsScope(chat: settings.chat, epoch: settings.epoch, anchor: self)
      let popover = NSPopover.workspacePanel(settings.panel(current), delegate: self)
      scope = current
      popup = popover
      popover.show(relativeTo: bounds, of: self, preferredEdge: .maxY)
      if !popover.isShown { popup = nil; scope = nil }
      setAccessibilityExpanded(popover.isShown)
    }

    func cancel() {
      choice = nil
      scope = nil
      popup?.performClose(nil)
    }

    func finish(_ current: ComposerToolsScope, _ action: @escaping () -> Void) {
      guard current.id == scope?.id, choice == nil, let popup, popup.isShown else { return }
      choice = action
      popup.performClose(nil)
    }

    func move(_ direction: MoveCommandDirection, in current: ComposerToolsScope) {
      // 工具浮窗可在主窗口保持键焦点时接收方向键。只在浮窗自己的控件链中移动。
      guard current.id == scope?.id, let popup, popup.isShown,
            let window = popup.contentViewController?.view.window else { return }
      if direction == .down { window.selectNextKeyView(nil) }
      if direction == .up { window.selectPreviousKeyView(nil) }
    }

    func popoverDidClose(_ notification: Notification) {
      guard let closed = notification.object as? NSPopover, closed === popup else { return }
      let action = choice
      choice = nil
      popup = nil
      setAccessibilityExpanded(false)
      guard let action, let current = scope else { scope = nil; return }
      // 只在本浮窗收起后推动表单。切换聊天、身份、关闭窗口均使旧回调失效。
      DispatchQueue.main.async { [weak self] in
        guard let self, self.scope?.id == current.id, self.window != nil,
              let settings = self.settings, settings.chat == current.chat,
              settings.epoch == current.epoch, !settings.terminating else { return }
        self.scope = nil
        action()
      }
    }

    override func accessibilityPerformPress() -> Bool {
      guard isEnabled, window != nil else { return false }
      showTools()
      return true
    }
    override func accessibilityPerformShowMenu() -> Bool { accessibilityPerformPress() }
    override func keyDown(with event: NSEvent) {
      if event.specialKey == .downArrow || event.specialKey == .upArrow {
        showTools()
      } else { super.keyDown(with: event) }
    }
  }

  func makeNSView(context: Context) -> Anchor {
    let button = Anchor()
    button.target = button
    button.action = #selector(Anchor.showTools)
    button.isBordered = false
    button.image = NSImage(systemSymbolName: "plus", accessibilityDescription: nil)
    button.setAccessibilityRole(.menuButton)
    button.setAccessibilityExpanded(false)
    button.setAccessibilityIdentifier("composer.add")
    return button
  }

  func updateNSView(_ button: Anchor, context: Context) {
    let label = appText("workspace.add_tools_107cf39ac")
    button.configure(self)
    button.title = compact ? "" : label
    button.imagePosition = compact ? .imageOnly : .imageLeading
    button.toolTip = appText("workspace.add_attachments_screenshots_ta_72d590318")
    button.setAccessibilityLabel(label)
  }

  static func dismantleNSView(_ button: Anchor, coordinator: ()) { button.configure(nil) }

  func sizeThatFits(_ proposal: ProposedViewSize, nsView: Anchor, context: Context) -> CGSize? {
    CGSize(width: compact ? 26 : nsView.intrinsicContentSize.width + 8, height: 32)
  }
}

// 只改变选项的呈现和收起顺序。按钮仍使用原动作、可用条件及所在聊天的权限判断。
private struct ComposerActionStyle: PrimitiveButtonStyle {
  let finish: (@escaping () -> Void) -> Void

  func makeBody(configuration: Configuration) -> some View {
    Choice(configuration: configuration, finish: finish)
  }

  private struct Choice: View {
    let configuration: PrimitiveButtonStyleConfiguration
    let finish: (@escaping () -> Void) -> Void
    @Environment(\.isEnabled) private var enabled
    @State private var hover = false
    @FocusState private var focused: Bool

    private func choose() {
      if enabled { finish { configuration.trigger() } }
    }

    var body: some View {
      Button(action: choose) {
        configuration.label
          .frame(maxWidth: .infinity, minHeight: 22, alignment: .leading)
          .padding(.horizontal, 8).padding(.vertical, 2)
          .contentShape(Rectangle())
      }
      .buttonStyle(.plain)
      .focusable(true)
      .focused($focused)
      .onKeyPress(.return) { choose(); return .handled }
      .background((hover || focused) && enabled ? Color.accentColor.opacity(0.15) : .clear,
                  in: RoundedRectangle(cornerRadius: 6))
      .onHover { hover = $0 }
    }
  }
}

private struct ComposerToolsScope: Identifiable {
  let id = UUID()
  let chat: String?
  let epoch: Int64
  weak var anchor: ComposerToolsAnchor.Anchor?
}


struct MainView: View {
  // 退出时 SwiftUI 会同时禁用工作区控件。若按钮仍持有焦点，AppKit 会在布局中
  // 重新遍历键盘焦点链。先交还本按钮的焦点，编辑器和正在输入的文本不受影响。
  static func releaseToolButtonForQuit(in windows: [NSWindow]) {
    for window in windows where window.firstResponder is ComposerToolsAnchor.Anchor {
      window.makeFirstResponder(nil)
    }
  }

  @State private var selectedProjectChat: String?
  @State private var expandedChatGroups: Set<String> = []
  @State private var chatBatch: ChatBatchScope?
  @EnvironmentObject var store: WorkspaceStore
  @Environment(\.openSettings) private var openSettings
  @State private var toolbarHint: (text: String, distanceFromRight: CGFloat)?
  @State private var grantsVisible = false
  @State private var recoveryVisible = false
  @State private var fileHistoryVisible = false
  @State private var composerGoalRequest: UUID?
  @State private var compactComposerTools = false
  @State private var composerScheduleRequest: UUID?
  @State private var composerPlanRequest: UUID?
  @State private var composerDraftRequest: UUID?
  @State private var composerCompanionRequest: UUID?
  @State private var composerPlanWanted: Bool?
  @State private var skillDraft: PrivateSkillDraft?
  @State private var suggestedSkill: SkillDraftSuggestion?
  @State private var chatScroll = ChatScrollCoordinator()
  @State private var chatRows = ChatRowRegistry()
  @State private var pageTransition = ConversationPageTransition()
  private var filePageVisible: Bool { fileHistoryVisible || store.selectedReceipt != nil }
  private let sidebarInset: CGFloat = 16
  var body: some View {
    NavigationSplitView {
      VStack(alignment: .leading, spacing: 0) {
        Text("Dunlin Copilot").font(.headline).foregroundStyle(.secondary)
          .padding(.horizontal, sidebarInset + 4).padding(.vertical, 10)
        sidebarList.id(store.chatCatalogLoaded)
        Divider().padding(.horizontal, sidebarInset)
        VStack(spacing: 4) {
          Button {
            store.route = "archive"
          } label: {
            SidebarNavigationLabel(appText("archived_chats.archived_82395d423"), symbol: "archivebox")
          }
          .foregroundStyle(.secondary)
          .disabled(!store.canNavigateChats || store.creatingChat || store.switchingModel || store.workspacePlanning || store.workspaceSaving)
          .help(appText("workspace.view_archived_chats_4db022dd9")).accessibilityIdentifier("chat.archive-list")
          SettingsLink {
            SidebarNavigationLabel(appText("workspace.settings_da9fc8ba9"), symbol: "gearshape")
          }.help(appText("workspace.open_settings_37aa6ad6a")).accessibilityIdentifier("settings.open")
        }.buttonStyle(.plain).padding(.horizontal, sidebarInset).padding(.top, 8).padding(.bottom, 16)
      }.background {SidebarBackdrop().ignoresSafeArea()}.navigationSplitViewColumnWidth(min: 220, ideal: 246, max: 300)
    } detail: {
      ZStack {
        VStack(spacing: 0) {
      if let notice = store.pluginFaultNotice {
        HStack {
          Label(notice.message,systemImage:"exclamationmark.triangle").font(.callout)
            .accessibilityIdentifier("plugin.fault.notice")
          Spacer()
          Button(appText("approval_arguments.view_log_659875587")) {
            store.settingsSection = "插件"
            store.pluginSettingsPage = .faultLog(notice.faultID)
            if store.pluginFaultNotice == notice { store.pluginFaultNotice = nil }
            openSettings()
          }.accessibilityIdentifier("plugin.fault.notice.log")
          Button {
            if store.pluginFaultNotice == notice { store.pluginFaultNotice = nil }
          } label: {
            Image(systemName: "xmark")
          }.help(appText("workspace.close_plugin_hint_8d7751312")).accessibilityLabel(appText("workspace.close_plugin_hint_8d7751312")).accessibilityIdentifier("plugin.fault.notice.dismiss")
        }.padding(12).background(.orange.opacity(0.1))
      }
          if store.route == "search" {
            HistorySearchView().id(store.identityEpoch).id(store.historySearchGeneration)
          } else if store.route == "plugin" {
            PluginPageView(pageID:store.pluginPageID)
          } else if store.route == "agents" {
            AgentCollaborationView()
          } else if store.route == "tools" {
            ToolRecordsView()
          } else if store.route == "projects" {
            ProjectsView()
          } else if store.route == "project", let project = store.currentProject {
            ProjectHomeView(project: project)
          } else if store.route == "projectSettings", let project = store.editingProject {
            ProjectEditor(project: project, embedded: true).id(project.id)
          } else if store.route == "archive" {
            ArchivedChatsView()
          } else {
            if let project = store.currentProject, !project.available {
              HStack {
                Label(appLabel(project.availability), systemImage: "exclamationmark.triangle")
                Spacer()
                Button(appText("workspace.reconnect_chat_532a91139"), action: store.chooseChatWorkspace)
                  .disabled(store.selectedChat?.active == true || store.workspacePlanning || store.workspaceSaving)
                Button(appText("project_sidebar_header.item_properties_2ac8aa72c")) { store.editProject(project) }
              }.padding().background(.orange.opacity(0.08))
            }
            conversationPages
          }
          if !store.error.isEmpty && !showsCompactionIssue && !showsFailedReply && !showsInlineRunIssue { errorBanner }
        }.frame(maxWidth: .infinity,maxHeight:.infinity)
          .onDrop(of: [FileDropReader.type], isTargeted: nil) { store.receiveFileDrop($0, asPaths: false) }
          .onChange(of: store.livePlanCheckpoint) { _, run in
            if run != nil { store.reloadPendingAttachment() }
          }
          .opacity(filePageVisible ? 0 : 1).allowsHitTesting(!filePageVisible).accessibilityHidden(filePageVisible)
        if fileHistoryVisible {
          FileHistoryListView { fileHistoryVisible = false }
            .opacity(store.selectedReceipt == nil ? 1 : 0)
            .allowsHitTesting(store.selectedReceipt == nil).accessibilityHidden(store.selectedReceipt != nil)
        }
        if let selection = store.selectedReceipt {
          FileReceiptView(selection: selection) { store.selectedReceipt = nil }.id(selection.id)
        }
      }.background {PluginAppearanceBackdrop()}
        .navigationTitle(
          filePageVisible && store.route != "chat" ? (store.selectedReceipt == nil ? appText("file_history.document_change_records_7f11706f7") : appText("file_history.document_changes_4d016b2f1")) : store.route == "search" ? appText("workspace.search_chat_5dd8ebbd6") : store.route == "agents" ? appText("agent_collaboration.agent_collaboration_45385d778") : store.route == "tools" ? appText("tool_records.tool_execution_record_bfe6dcc87") : store.route == "projects"
            ? appText("common.project")
            : store.route == "archive"
              ? appText("archived_chats.archived_82395d423")
              : ["project", "projectSettings"].contains(store.route)
                ? (store.currentProject?.name ?? appText("common.project")) : (store.selectedChat?.title ?? appText("common.new_chat"))
        )
        .overlay(alignment: .top) {
          if let hint = toolbarHint {
            GeometryReader { bounds in
              Text(hint.text).font(.callout)
                .padding(.horizontal, 10).padding(.vertical, 6)
                .background(.regularMaterial, in: RoundedRectangle(cornerRadius: 8))
                .shadow(color: .black.opacity(0.12), radius: 4, y: 2)
                .fixedSize()
                .position(x: max(100, min(bounds.size.width - 100, bounds.size.width - hint.distanceFromRight)), y: 18)
                .accessibilityIdentifier("toolbar.hint")
            }.allowsHitTesting(false)
          }
        }
        .onReceive(NotificationCenter.default.publisher(for: NSWindow.didResignKeyNotification)) { _ in
          toolbarHint = nil
        }
        .toolbar {
          ToolbarItemGroup(placement: .primaryAction) {
            Menu {
              ForEach(store.identities.filter { !$0.hidden }) { identity in
                Button(identity.displayName + (identity.selected ? " ✓" : "")) {
                  store.switchIdentity(identity)
                }
                .disabled(identity.selected || !store.canRequestIdentitySwitch)
              }
              Divider()
              Button(appText("workspace.manage_identity_01b18a50a")) {
                store.showSettings("身份与家庭", using: openSettings)
              }
            } label: {
              Label(store.currentIdentity?.interfaceName ?? appText("workspace.local_identity_ac0129db8"), systemImage: "person.crop.circle")
            }
            .disabled(!store.canRequestIdentitySwitch)
            .labelStyle(.titleAndIcon).fixedSize()
            .accessibilityLabel(appText("archived_chats.status_1421f6bf1", "\(store.currentIdentity?.interfaceName ?? appText("workspace.local_identity_ac0129db8"))"))
            .help(appText("workspace.toggle_identity_3b93ab1e2")).accessibilityIdentifier("identity.menu")
            Button {
              grantsVisible = true
            } label: {
              ToolbarNavigationLabel(title: appText("settings.grants"), symbol: "lock.shield")
            }.help(appText("workspace.view_tool_authorization_record_07c84022d"))
            .onHover { showHint(appText("workspace.view_tool_authorization_record_07c84022d"), hovering: $0) }.accessibilityIdentifier("grants.open")

          }
          ToolbarSpacer(.fixed, placement: .primaryAction)
          conversationToolbar
        }
    }
    .onChange(of: store.profiles) { _, profiles in
      if !profiles.isEmpty, store.selected == nil, store.route == "chat", !store.busy {
        store.reload()
      }
    }
    .onChange(of: store.selected, initial: true) { old, new in
      if let old, old != new { closeFilePages() }
      if new != selectedProjectChat { selectedProjectChat = nil }
      store.selectChat(from: old, to: new)
      store.refreshPersistentBashPreference()
    }
    .onChange(of: store.route) { _, route in
      closeFilePages()
      if route == "chat", let id = store.selected { store.restoreChatMetadata(id) }
    }
    .onChange(of: store.configurationReady) { _, _ in
      store.refreshPersistentBashPreference()
    }
    .onChange(of: store.selectedChatBusy) { _, running in
      if !running { store.refreshPersistentBashPreference() }
    }
    .onChange(of: store.identityEpoch) { _, _ in
      selectedProjectChat = nil
      chatBatch = nil
      expandedChatGroups.removeAll()
      store.refreshPersistentBashPreference()
      skillDraft = nil
      refreshSkillSuggestion(skillSuggestionSource)
      grantResultText = nil
      grantsVisible = false
      recoveryVisible = false
      fileHistoryVisible = false
    }
    .onChange(of: skillSuggestionSource, initial: true) { _, source in
      refreshSkillSuggestion(source)
    }
    .frame(minWidth: 1000, minHeight: 620)
    .font(.body)
    .environment(\.chatBodySize, CGFloat(store.generalPreferences.textSize.points))
    .environment(\.chatHTMLPalette,store.themeHTMLPalette).preferredColorScheme(store.themeScheme).tint(store.themeTint).background {PluginAppearanceBackdrop(conversation:false)}.foregroundStyle(store.themeText)
    .sheet(isPresented: $store.mediaVisible) { MediaCallSetup() }
    .sheet(isPresented: $recoveryVisible) { RecoveryView() }
    .sheet(item: $store.cleanupChat) { chat in ChatCleanupView(chat: chat) }
    .sheet(item: $chatBatch) { scope in ChatBatchView(scope: scope) }
    .sheet(item: $store.remembering) { selection in MemoryEditor(selection: selection) }
    .sheet(item: $skillDraft) { draft in SkillDraftEditor(draft: draft) }
    .sheet(isPresented: $grantsVisible) { grantsPanel }
    .sheet(
      item: Binding(
        get: { store.editingProject?.revision == 0 ? store.editingProject : nil },
        set: { store.editingProject = $0 })
    ) { project in ProjectEditor(project: project) }
    .sheet(item: $store.openedDocument) { doc in ProjectDocumentView(document: doc) }
    .sheet(item: $store.skillScope) { SkillsSheet(target: $0) }
    .sheet(item: $store.modelSwitchPlan) { review in ModelSwitchView(review: review) }
    .sheet(item: $store.workspaceReview) { review in ChatWorkspaceView(review: review) }
    .sheet(item: $store.attachmentSelection) { selection in AttachmentPreviewView(selection: selection) }
  }
  private func showHint(_ text: String, hovering: Bool) {
    if hovering, let window = NSApp.keyWindow {
      toolbarHint = (text, window.frame.width - window.mouseLocationOutsideOfEventStream.x)
    } else if toolbarHint?.text == text {
      toolbarHint = nil
    }
  }

  @ToolbarContentBuilder
  private var conversationToolbar: some ToolbarContent {
    if let chat = store.selectedChat, store.route == "chat" {
      ToolbarItemGroup(placement: .primaryAction) {
        Button {
          closeFilePages()
          store.openToolRecords()
        } label: {
          ToolbarNavigationLabel(title: appText("agent_collaboration.tool_recording_b2c89324c"), symbol: "wrench.and.screwdriver")
        }.help(appText("workspace.view_tool_execution_record_dd356621a"))
          .onHover { showHint(appText("workspace.view_tool_execution_record_dd356621a"), hovering: $0) }.accessibilityIdentifier("tools.open")
        Menu {
          Button(appText("workspace.rename_chat_0133e5bf0")) { store.renameChat(chat) }
          Button(chat.pinned ? appText("project_views.untop_c92179b74") : appText("workspace.top_chat_856e892a3")) {
            store.updateChat(chat, field: "pinned", value: !chat.pinned)
          }
          Button(appText("workspace.archive_chat_f37db12d4")) { store.updateChat(chat, field: "archived", value: true) }
          moveMenu(chat)
          Menu(appText("data_settings.export_chat_fa8b4d9b8")) {
            ForEach(TranscriptFormat.allCases, id: \.self) { format in
              Button(format.label) { store.exportTranscript(chat, format: format) }
            }
          }.disabled(store.messagesLoading || store.messageReadError != nil)
          Button(appText("workspace.recovery_pending_results_c6d6c5c45")) { recoveryVisible = true }
          Button(appText("workspace.file_change_record_4de36065c")) { store.selectedReceipt = nil; fileHistoryVisible = true }
          if !chat.project.isEmpty {
            Button(appText("workspace.reconnect_chat_workspace_7615c7084"), action: store.chooseChatWorkspace)
              .disabled(!store.canChooseChatWorkspace)
          }
          Button(appText("project_views.delete_chat_159f97e25"), role: .destructive) { store.removeChat(chat) }
        } label: {
          ToolbarNavigationLabel(title: appText("workspace.chat_operations_17f4d28c9"), symbol: "ellipsis")
        }
        .disabled(store.selectedChatBusy)
        .menuIndicator(.hidden)
        .accessibilityLabel(appText("workspace.chat_operations_17f4d28c9")).help(appText("workspace.more_chat_operations_including_aa6ec563e"))
        .onHover { showHint(appText("workspace.more_chat_operations_d6480e08b"), hovering: $0) }.accessibilityIdentifier("chat.more")
        .id(AppLanguage.shared.code)
        if store.isProject {
          Button {
            if filePageVisible || store.conversationPage != "chat" {
              closeFilePages()
              store.conversationPage = "chat"
              store.inspectorVisible = true
            } else {
              store.inspectorVisible.toggle()
            }
          } label: {
            ToolbarNavigationLabel(title: appText("workspace.checker_fc48a7f23"), symbol: "sidebar.right")
          }.help(store.inspectorVisible ? appText("workspace.close_project_checker_84c360f12") : appText("workspace.show_item_checker_20d67c32a"))
            .onHover { showHint(appText("workspace.show_close_item_8a7fcb88c"), hovering: $0) }
        }
      }
      ToolbarItem(placement: .primaryAction) {
        ConversationPagePicker(selection: conversationPageSelection)
          .id(chat.id)
          .onDisappear { pageTransition.cancel() }
      }
    }
  }

  private var conversationPages: some View {
    let showingChat = store.selected == nil || store.conversationPage == "chat"
    return ZStack {
      // Keep the transcript mounted so changing pages preserves the lazy scroll layout.
      HStack(spacing: 0) {
        GeometryReader { viewport in
          chatPage.frame(width: viewport.size.width, height: viewport.size.height, alignment: .top)
        }
        if store.inspectorVisible && store.isProject && store.route == "chat" {
          Divider()
          inspector.frame(width: 282)
        }
      }
      .opacity(showingChat ? 1 : 0)
      .allowsHitTesting(showingChat)
      .accessibilityElement(children: .contain)
      .accessibilityHidden(!showingChat)
      .disabled(!showingChat)
      if !showingChat {
        switch store.conversationPage {
        case "calls": MediaHistoryView()
        case "tools": ToolRecordsView()
        case "trajectory": TrajectoryView(embedded: true)
        default: EmptyView()
        }
      }
    }
  }

  private var chatPage: some View {
    VStack(spacing: 0) {
      if store.selected == nil && !store.chatCatalogLoaded {
        let loadError = store.workspaceStartupError ?? store.error
        if loadError.isEmpty {
          ProgressView(appText("workspace.reading_local_workspace_c87280e3c")).frame(maxWidth: .infinity, maxHeight: .infinity)
        } else {
          ContentUnavailableView {
            Label(appText("workspace.workspace_readable_now_ec3699389"), systemImage: "externaldrive.badge.exclamationmark")
          } description: {
            Text(loadError)
          } actions: {
            Button(appText("common.retry"), action: store.retryWorkspaceLoad)
              .accessibilityIdentifier("workspace.retry")
          }
        }
      } else if store.profiles.isEmpty && store.selected == nil {
        FirstLaunchView()
      } else {
        if store.messagesLoading && store.messages.isEmpty && !showsCompactionIssue {
          ProgressView(appText("workspace.reading_chat_225b29dd5")).frame(maxWidth: .infinity, maxHeight: .infinity)
        } else if let error = store.messageReadError, store.messages.isEmpty, !showsCompactionIssue {
          ContentUnavailableView {
            Label(appText("workspace.could_read_chat_record_e850d5a92"), systemImage: "exclamationmark.bubble")
          } description: {
            Text(error)
          } actions: {
            Button(appText("common.retry"), action: store.loadMessages)
          }
        } else if store.messages.isEmpty && !store.selectedChatBusy && !showsCompactionIssue {
          NewConversationView()
        } else {
          conversation
        }
        if let summary = store.currentChildren ?? store.selected.flatMap({ store.workerChildren[$0] }) {
          Label(summary, systemImage: "person.3")
            .font(.caption.monospacedDigit()).chatContentColumn()
            .accessibilityIdentifier("chat.agent.children")
        }
        if let chat = store.selected, store.taskProgressChat == chat, let progress = store.taskProgress,
           !progress.todos.isEmpty || progress.hasHistory == true {
          AgentTaskProgressView(progress: progress, running: store.selectedChatBusy, chat: chat)
            .id(store.selected).chatContentColumn().padding(.vertical, 4)
        }
        floatingNotice
          .chatContentColumn()
          .padding(.bottom, 6)
          .zIndex(1)
        if let question = store.imageQuestion {
          DockerImageChecklist(question: question).id(question.id).chatContentColumn().padding(.bottom, 6)
        }
        composer.fixedSize(horizontal: false, vertical: true)
      }
    }
    .frame(maxWidth: .infinity, maxHeight: .infinity)
  }

  // Keep the active notice above the editor when scrolling. The transcript
  // retains historical outcomes and all recovery / receipt checks.
  private var floatingOutcome: AgentTurnOutcome? {
    guard !store.selectedChatBusy, let outcome = store.turnOutcomes.last,
          outcome.limitView(store.profileID).show_notice else { return nil }
    return outcome
  }

  @ViewBuilder private var floatingNotice: some View {
    if let wait = store.rateWait, store.selectedChatBusy {
      TimelineView(.periodic(from: .now, by: 1)) { tick in
        LimitBanner(title: wait.label(at: tick.date), detail: appText("workspace.progress_saved_84fb4148b")) { EmptyView() }
      }
    } else if let outcome = floatingOutcome {
      AgentTurnOutcomeView(store: store, outcome: outcome) { recoveryVisible = true }
        .id(outcome.id)
    } else if !store.selectedChatBusy, let limit = store.selectedQuotaLimit, !store.hasCurrentQuotaOutcome {
      LimitBanner(title: limit.limitTitle, detail: appText("workspace.still_send_ed1f858a1")) { EmptyView() }
        .accessibilityIdentifier("chat.quota.advisory")
    }
  }

  private var activityLabel: String? {
    store.activity.last ?? store.selected.flatMap { store.agentWorkflowActivity[$0] }
  }
  private var visibleMessages: [Message] {
    store.messages.filter {
      ($0.role == "user" || $0.role == "assistant" || $0.role == "tool" || $0.role == "reference")
        && ($0.role == "tool" || !$0.content.trimmingCharacters(in: .whitespacesAndNewlines).isEmpty
          || (store.showReasoning
            && ($0.reasoning?.isEmpty == false || $0.reasoningUnavailable == true)))
    }
  }
  // 延迟滚动只借用当前数据源。旧身份或旧会话的布局不能移动新窗口的滚动位置。
  private func scrollAction(_ proxy: ScrollViewProxy, target: ChatScrollTarget) -> (String?) -> Void {
    { [weak store] anchor in
      guard let store, !store.terminating, store.identityEpoch == target.epoch, store.selected == target.chat,
            store.jumpToMessage == (anchor == nil ? nil : target.sequence) else { return }
      proxy.scrollTo(anchor ?? "end", anchor: anchor == nil ? .bottom : .center)
    }
  }

  private var conversation: some View {
    let history = ChatToolHistory(visibleMessages)
    let floatingID = floatingOutcome?.id
    let outcomes = AgentTurnOutcome.placements(store.turnOutcomes.filter { $0.id != floatingID }, visibleSequences: history.messages.compactMap(\.sequence))
    let lastUser = history.messages.last { $0.role == "user" }
    let liveTool = store.activeToolSummary
    let liveToolAnchor = history.messages.last?.id ?? ""
    let target = ChatScrollTarget(epoch: store.identityEpoch, chat: store.selected, sequence: store.jumpToMessage,
                                  anchor: store.jumpToMessage.map { history.scrollTarget($0) },
                                  count: store.messages.count, lastID: store.messages.last?.id)
    return ScrollViewReader { proxy in
      let move = scrollAction(proxy, target: target)
      ScrollView {
        VStack(alignment: .leading, spacing: 16) {
          ForEach(outcomes[-1] ?? []) { outcome in
            AgentTurnOutcomeView(store: store, outcome: outcome) { recoveryVisible = true }
          }
          if history.details[""] != nil || (liveToolAnchor.isEmpty && liveTool != nil) {
            ChatToolHistorySection(anchor: "", messages: history.details[""] ?? [],
                                   focus: store.jumpToMessage, active: liveToolAnchor.isEmpty ? liveTool : nil)
          }
          ChatHistoryRows(messages: history.messages, registry: chatRows) { m in
            Group {
              if m.media?["kind"] == "start" {
                Label(appText("workspace.call_begun_617137a2c"),systemImage:"phone").font(.caption).foregroundStyle(.secondary).frame(maxWidth:.infinity)
              } else if m.role == "reference" {
                VStack(alignment:.leading,spacing:8) {
                  Label(appText("workspace.recoveration_statement_checkpo_41f75c9ee"),systemImage:"arrow.uturn.backward").font(.caption).foregroundStyle(.secondary)
                  if ChatLongSource.needsPreview(m.content) {
                    ChatLongSource(source: m.content)
                  } else {
                    Text(m.content).textSelection(.enabled).font(.callout)
                  }
                }.frame(maxWidth:.infinity,alignment:.leading).padding(14).background(store.themeSurface,in:RoundedRectangle(cornerRadius:12))
              } else if m.role == "user" {
                HStack {
                  Spacer(minLength: 60)
                  VStack(alignment: .leading, spacing: 10) {
                    if let media=m.media {MediaSourceLabel(media:media)}
                    if ChatLongSource.needsPreview(m.content) {
                      ChatLongSource(source: m.content)
                    } else if !m.content.isEmpty {
                      Text(m.content).textSelection(.enabled).font(.system(size: store.generalPreferences.textSize.points))
                    }
                    if let chat = store.selected {
                      ForEach(m.committedAttachments) { attachment in
                        AttachmentCard(attachment: attachment, chat: chat)
                      }
                    }
                    if m.id == lastUser?.id && store.canEditLatestMessage(m) {
                      Button(appText("workspace.edit_redeal_964e432bb")) { store.editLatestMessage(m) }
                        .buttonStyle(.plain).font(.caption).foregroundStyle(.secondary)
                        .help(appText("workspace.creates_branch_before_message_2adbc09fd"))
                        .accessibilityIdentifier("chat.message.editLatest")
                    }
                  }.padding(
                    .horizontal, 14
                  ).padding(.vertical, 10).background(
                    Color.primary.opacity(0.045), in: RoundedRectangle(cornerRadius: 14))
                }
              } else {
                VStack(alignment: .leading, spacing: 12) {
                  HStack(spacing: 8) {
                    ChatAssistantHeader(
                      showAvatar: !store.isProject, modelName: store.isProject ? nil : m.modelName)
                      .frame(maxWidth: .infinity, alignment: .leading)
                    skillDraftAction(for: m, inHeader: true)
                  }
                  VStack(alignment: .leading, spacing: 16) {
                    if let media=m.media {MediaSourceLabel(media:media)}
                    if store.showReasoning,
                      m.reasoning?.isEmpty == false || m.reasoningUnavailable == true
                    {
                      PublicReasoningView(
                        text: m.reasoning ?? "", kind: m.reasoningKind ?? "reasoning",
                        unavailable: m.reasoningUnavailable == true, sourceChat: store.selected, sequence: m.sequence)
                    }
                    if !m.content.isEmpty {
                      ChatHTMLContent(source: m.content, taskResult: history.details[m.id] != nil)
                    }
                  }.frame(maxWidth: .infinity, alignment: .leading)
                    .padding(.leading, store.isProject ? 0 : 37)
                }
              }
            }.id(m.id).padding(store.jumpToMessage == m.sequence ? 8 : 0).background(
              store.jumpToMessage == m.sequence ? Color.accentColor.opacity(0.07) : .clear,
              in: RoundedRectangle(cornerRadius: 12)
            )
            .contextMenu {
              if !m.content.isEmpty {
                Button(appText("workspace.open_message_5d7fd21f1")) {
                  NSPasteboard.general.clearContents()
                  NSPasteboard.general.setString(m.content, forType: .string)
                }
                Button(appText("workspace.save_memory_candidate_431adc1a4")) { store.remember(m) }
                skillDraftAction(for: m)
              }
            }
            ForEach(m.sequence.flatMap { outcomes[$0] } ?? []) { outcome in
              AgentTurnOutcomeView(store: store, outcome: outcome) { recoveryVisible = true }
            }
            let active = m.id == liveToolAnchor ? liveTool : nil
            if history.details[m.id] != nil || active != nil {
              ChatToolHistorySection(anchor: m.id, messages: history.details[m.id] ?? [],
                                     focus: store.jumpToMessage, active: active)
            }
          }
          if let error = store.turnOutcomesError {
            Label(error, systemImage: "exclamationmark.triangle").font(.callout).foregroundStyle(.secondary)
          }
          if !store.live.isEmpty || (store.showReasoning && !store.liveReasoning.isEmpty) {
            VStack(alignment: .leading, spacing: 12) {
              ChatAssistantHeader(
                showAvatar: !store.isProject, modelName: store.isProject ? nil : store.liveModelName
              )
              VStack(alignment: .leading, spacing: 16) {
                if store.showReasoning, !store.liveReasoning.isEmpty {
                  PublicReasoningView(text: store.liveReasoning, kind: store.liveReasoningKind)
                }
                if !store.live.isEmpty { ChatHTMLContent(source: store.live, allowsAnimation: false) }
              }.frame(maxWidth: .infinity, alignment: .leading)
                .padding(.leading, store.isProject ? 0 : 37)
            }
          }
          if let chat = store.selected, !latestFileReceipts.isEmpty {
            DisclosureGroup(appText("file_history.document_change_records_7f11706f7")) {
              ForEach(latestFileReceipts) { receipt in
                Button {
                  store.selectedReceipt = FileReceiptSelection(id: receipt.id, chat: chat)
                } label: {
                  HStack(spacing: 12) {
                    Image(systemName: "doc.text").font(.title3)
                    VStack(alignment: .leading, spacing: 5) {
                      Text(receipt.path).fontWeight(.medium)
                      Text(receipt.status).font(.caption).foregroundStyle(receipt.color)
                    }
                    Spacer()
                    Text(appText("workspace.view_differences_b35001374")).font(.callout)
                  }
                }.buttonStyle(.plain).padding(16)
                  .background(Color.primary.opacity(0.035), in: RoundedRectangle(cornerRadius: 12))
                  .accessibilityIdentifier("chat.receipt." + receipt.id)
              }
            }
          }
          if store.selectedChatBusy && store.rateWait == nil && (isCompacting || activityLabel != nil) {
            HStack(spacing: 10) {
              if isCompacting {
                ProgressView().controlSize(.small).accessibilityHidden(true)
                Text(appText("agent_activity.compressing_context_57b37811e")).font(.caption).foregroundStyle(.secondary)
                  .accessibilityIdentifier("chat.context.compacting")
              } else {
                if liveTool == nil {
                  ProgressView().controlSize(.small).accessibilityHidden(true)
                  Text(activityLabel ?? appText("workspace.processing_574ec7517")).font(.caption).foregroundStyle(.secondary)
                    .lineLimit(1)
                }
                Spacer()
                Button(appText("workspace.view_execution_records_7715a51ff")) { store.openToolRecords() }.font(.caption)
              }
            }.padding(.vertical, 8)
          }
          if showsCompactionIssue {
            compactionIssue
          } else if showsFailedReply {
            failedReplyCard
          }
          QueuedMessagesView().id(store.selected)
          Color.clear.frame(height: 1).id("end")
        }.chatContentColumn().padding(.vertical, 16)
          .background { ChatViewport(scroll: chatScroll, target: target, move: move,
                                     rows: chatRows, visible: store.conversationPage == "chat") }
      }
        .frame(minHeight: 100, maxHeight: .infinity)
        .accessibilityIdentifier("chat.transcript")
        .defaultScrollAnchor(.bottom, for: .initialOffset)
        .onScrollPhaseChange { _, phase in
          if phase == .interacting || phase == .decelerating { chatScroll.beginInteraction() }
          if phase == .idle { chatScroll.endInteraction() }
        }
        .onDisappear { chatScroll.disappear() }
        .overlay(alignment: .bottomTrailing) {
          if chatScroll.showsLatest {
            Button(appText("workspace.back_latest_1c59875d3"), systemImage: "arrow.down") {
              // 普通上翻没有定位锚点。重复发布 nil 会让整页历史在按钮动作返回前重排。
              if store.jumpToMessage != nil { store.jumpToMessage = nil }
              chatScroll.latest { move(nil) }
            }.buttonStyle(.bordered).padding(12)
              .accessibilityIdentifier("chat.scroll.latest")
          }
        }
    }
  }
  private var composer: some View {
    VStack(alignment: .leading, spacing: 8) {
      if let chat = store.selectedChat, !chat.workspace.isEmpty, chat.workspaceAvailable == false {
        Label(appText("workspace.bound_working_area_c29563dd0"), systemImage: "exclamationmark.triangle")
          .font(.caption).foregroundStyle(.secondary)
          .accessibilityIdentifier("chat.workspace.unavailable")
      }
      if let chat=store.selectedChat, !store.pluginClients.isEmpty {PluginClientDock(chat:chat.id)}
      if let project = store.currentProject, !project.context.isEmpty {
        DisclosureGroup(
          appText("workspace.project_information_a0943e4cc", "\(store.selectedProjectReferences.count)", "\(project.context.count)")
        ) {
          VStack(alignment: .leading, spacing: 8) {
            ForEach(project.context, id: \.self) { path in
              HStack {
                Toggle(
                  path,
                  isOn: Binding(
                    get: { store.selectedProjectReferences[path] != nil },
                    set: { store.selectProjectReference(project, path: path, enabled: $0) })
                )
                .toggleStyle(.checkbox).disabled(store.busy)
                Spacer()
                if let hash = store.selectedProjectReferences[path] {
                  Text(String(hash.prefix(8))).font(.caption.monospaced()).foregroundStyle(
                    .secondary)
                }
                Button(appText("data_settings.preview_13d61fea9")) { store.readProjectDocument(project, path: path) }.buttonStyle(.plain)
              }
            }
            Text(appText("workspace.sends_only_version_82e43b9de")).font(.caption2).foregroundStyle(.secondary)
          }.padding(.top, 8)
        }.font(.caption).accessibilityIdentifier("chat.projectReferences")
      }
      composerAttachments
      if let review = store.selectedReviewID {
        HStack(spacing: 10) {
          Label(appText("trajectory.waiting_confirmation_e47bea01c"), systemImage: "hand.raised")
            .font(.callout).accessibilityIdentifier("chat.currentActivity")
          Button(appText("workspace.view_request_833e1105a")) { store.showPendingRequest(review) }
            .controlSize(.small)
            .help(appText("workspace.restarts_details_9fd56c16a"))
            .accessibilityIdentifier("chat.review.show")
        }
      } else if store.selectedChatBusy && store.rateWait == nil && !isCompacting {
        let activity = store.activeToolSummary?.summary ?? appText("workspace.processing_574ec7517")
        Text(verbatim: activity).font(.callout).foregroundStyle(.secondary)
          .lineLimit(1).truncationMode(.middle).help(activity)
          .accessibilityIdentifier("chat.currentActivity")
      }
      ComposerTextView(
        text: Binding(get: { store.draft }, set: { store.editDraft($0) }),
        sendKey: store.generalPreferences.sendKey,
        textSize: store.generalPreferences.textSize.points,
        enabled: store.selected != nil && !store.creatingChat && store.conversationPage == "chat",
        canSubmit: store.canSendMessage && (store.selectedChatBusy || store.selectedChatChanges == nil),
        submit: store.send, pastePNG: store.pasteAttachment,
        unsupportedImage: { store.attachmentError = appText("workspace.version_supports_pasting_png_9d269c6ce") },
        dropFiles: { store.receiveFileDrop($0, asPaths: true) }
      )
      .fixedSize(horizontal: false, vertical: true).accessibilityIdentifier("chat.input")
      .onDrop(of: [FileDropReader.type], isTargeted: nil) { store.receiveFileDrop($0, asPaths: true) }
      composerFooter
      if store.selectedChatBusy && store.rateWait == nil {
        Text(store.canSendMessage
          ? appText("workspace.sends_queue_want_f8727a67c")
          : store.sendMessageHelp)
          .font(.caption).foregroundStyle(.secondary)
          .accessibilityIdentifier("chat.send.queueHint")
      }
      if let chat = store.selected, let changes = store.selectedChatChanges {
        ComposerControlsLayout {
          if let model = changes.model {
            Text(appText("workspace.model_checked_a8887a124", "\(store.profiles.first { $0.id == model.id }?.name ?? model.id)"))
              .lineLimit(1).truncationMode(.middle).frame(maxWidth: 200, alignment: .leading)
          }
          if !changes.schedules.isEmpty { Text(appText("chat_schedule.time_changes_processed_ecea6c173", "\(changes.schedules.count)")) }
          if !store.selectedChatBusy {
            Button(appText("workspace.processing_do_changes_a573a35d7")) {
              let epoch = store.identityEpoch
              store.applyDeferredChatChanges(chat: chat, epoch: epoch) { ready in
                if ready { store.deferredChatChangesDidResolve?(chat, epoch) }
              }
            }
            .disabled(store.selectedChatBusy || changes.applying || changes.reviewID != nil || store.switchingModel)
            .accessibilityIdentifier("chat.deferred.apply")
          }
          Button(appText("workspace.withdrawal_changes_5e9968b31")) { store.discardDeferredChatChanges(chat) }
            .disabled(changes.applying || changes.reviewID != nil || store.switchingModel)
            .accessibilityIdentifier("chat.deferred.discard")
        }.font(.caption).buttonStyle(.borderless).accessibilityIdentifier("chat.deferred")
      }
    }
    .padding(.horizontal, 12).padding(.vertical, 8)
    .background(store.themeSurface, in: RoundedRectangle(cornerRadius: 14))
    .overlay {
      RoundedRectangle(cornerRadius: 14).strokeBorder(Color.primary.opacity(0.12))
        .allowsHitTesting(false)
    }
    .chatContentColumn()
    .padding(.bottom, 10).padding(.top, 4)
  }

  private var composerFeaturePresenters: some View {
    // 收起工具列表时仍需保留各个操作的面板宿主。
    VStack {
      ChatGoalButton(openRequest: composerGoalRequest)
      ChatScheduleButton(openRequest: composerScheduleRequest)
      PlanModeButton(toggleRequest: composerPlanRequest, draftRequest: composerDraftRequest,
                     selectionChanged: { composerPlanWanted = $0 })
      if let chat = store.selected {
        ChatCompanions(chat: chat, openRequest: composerCompanionRequest)
      }
    }.hidden().frame(width: 1, height: 1).accessibilityHidden(true)
  }

  private var composerTools: some View {
    ComposerToolsAnchor(compact: compactComposerTools, chat: store.selected,
                        epoch: store.identityEpoch, terminating: store.terminating) { scope in
      AnyView(
        ViewThatFits(in: .vertical) {
          composerToolChoices(scope).fixedSize(horizontal: false, vertical: true)
          ScrollView { composerToolChoices(scope) }
        }
        .frame(width: 316)
        .padding(8)
        .environmentObject(store)
        .tint(store.themeTint)
        .onExitCommand { scope.anchor?.cancel() })
    }
    .fixedSize()
    .background { composerFeaturePresenters }
  }

  private func finishTools(_ scope: ComposerToolsScope, choice: @escaping () -> Void) {
    scope.anchor?.finish(scope) {
      guard store.selected == scope.chat, store.identityEpoch == scope.epoch, !store.terminating else { return }
      choice()
    }
  }

  private func composerToolChoices(_ scope: ComposerToolsScope) -> some View {
    VStack(alignment: .leading, spacing: 3) {
      Button(appText("workspace.add_file_420eb33b4"), systemImage: "paperclip", action: store.chooseAttachment)
        .disabled(!store.canOrganizeDraftAttachments || store.attachmentInteraction).accessibilityIdentifier("attachment.choose")
      Button(appText("workspace.screenshot_4669839dd"), systemImage: "camera.viewfinder", action: store.captureScreenshot)
        .disabled(!store.canEditAttachment || store.attachmentInteraction).accessibilityIdentifier("attachment.screenshot")
      Button(appText("workspace.skills_a26e0b1de"), systemImage: "sparkles") {
        if let id = store.selected { store.skillScope = SkillScope(scope: "chat", scopeID: id) }
      }.disabled(store.selected == nil || store.selectedChatBusy || store.attachmentInteraction)
        .accessibilityIdentifier("chat.skills")
      Divider()
      if store.selectedChatBusy {
        Button(appText("workspace.lead_round_next_a40c89e21"), systemImage: "arrow.turn.up.right") {
          store.steerMessage()
        }
        .disabled(!store.canSteerMessage)
        .accessibilityLabel(appText("workspace.guide_round_0c48b6720"))
        .accessibilityIdentifier("chat.steer")
        .help(appText("workspace.sends_only_text_b61efc585"))
        Divider()
      }
      Button(appText("chat_goal.chat_target_a33027fe8"), systemImage: "target") { composerGoalRequest = UUID() }
        .disabled(store.selected == nil || store.workspaceTransitioning || store.pendingIdentitySwitch != nil)
        .accessibilityIdentifier("goal.open")
      Button(appText("chat_schedule.time_job_f503121b7"), systemImage: "clock") { composerScheduleRequest = UUID() }
        .disabled(store.selected == nil || store.workspaceTransitioning || store.pendingIdentitySwitch != nil)
        .accessibilityIdentifier("schedule.open")
      Button { composerPlanRequest = UUID() } label: {
        Label(composerPlanWanted == nil ? appText("workspace.schedule_mode_reading_cc7df5a3d")
              : composerPlanWanted == true ? appText("workspace.plan_mode_opened_545bf1490") : appText("workspace.planned_mode_closed_b24007c1e"),
              systemImage: composerPlanWanted == true ? "checkmark.circle" : "list.clipboard")
      }
      .disabled(composerPlanWanted == nil || store.selected == nil || store.creatingChat
        || (store.selectedChatBusy && store.livePlanCheckpoint == nil))
      .accessibilityIdentifier("plan.mode")
      Button(appText("permission_mode_picker.draft_plan_24ede6473"), systemImage: "doc.text") { composerDraftRequest = UUID() }
        .disabled(store.selected == nil || store.creatingChat || store.pendingIdentitySwitch != nil)
        .accessibilityIdentifier("plan.draft.open")
      Divider()
      if let chat = store.selectedChat, chat.project.isEmpty {
        Button(chat.workspace.isEmpty ? appText("workspace.set_workspace_c2942027a") : appText("workspace.change_workspace_83327ea17"), systemImage: "folder",
               action: store.chooseChatWorkspace)
          .disabled(!store.canChooseChatWorkspace).accessibilityIdentifier("workspace.choose")
        if !chat.workspace.isEmpty {
          Button(appText("workspace.clear_workspace_455dc4eed"), action: store.clearChatWorkspace)
            .disabled(!store.canChooseChatWorkspace).accessibilityIdentifier("workspace.clear")
        }
      }
      if store.selected != nil, store.pluginClients.contains(where: { ($0.slots?.contains("shell.overlay") ?? false)
          || ["dsh-pet-live2d", "dsh-pet", "dsh-pet-sayaka", "dsh-pet-dafeiyu"].contains($0.package) }) {
        Button(appText("workspace.table_pet_279f3b24a"), systemImage: "pawprint") { composerCompanionRequest = UUID() }
          .accessibilityIdentifier("chat.companions")
      }
      if let chat = store.selected {
        let epoch = store.identityEpoch
        Toggle(isOn: Binding(
          get: { store.selectedPersistentBashPreference?.enabled ?? false },
          set: { value in
            finishTools(scope) {
              guard store.canChangePersistentBashPreference else { return }
              store.setPersistentBashPreference(value, chat: chat, epoch: epoch)
            }
          }
        )) {
          Text(store.persistentBashLoading ? appText("workspace.enduring_bash_reading_6dba1e730")
            : store.selectedPersistentBashPreference?.supported == false
              ? appText("workspace.enduring_bash_ben_chat_4d2cd29de") : appText("workspace.enduring_bash_ben_chat_f2dc48740"))
        }
        .toggleStyle(.checkbox).padding(.horizontal, 8).frame(minHeight: 26)
        .focusable(true)
        .disabled(!store.canChangePersistentBashPreference)
        .help(appText("workspace.keeps_bash_variable_42188478a"))
        .accessibilityIdentifier("chat.shell.persistent")
        if store.persistentBashError != nil || store.selectedPersistentBashPreference == nil {
          Button(appText("workspace.reread_enduring_bash_settings_a25b28beb")) { store.refreshPersistentBashPreference() }
            .disabled(store.persistentBashLoading)
            .accessibilityIdentifier("chat.shell.reload")
        }
        Divider()
      }
      Button(appText("workspace.view_tool_authorizations_437fccdb8"), systemImage: "lock.shield") { grantsVisible = true }
        .disabled(store.attachmentInteraction).accessibilityIdentifier("chat.grants")
      Button(appText("workspace.phone_call_5f45a6c8d"), systemImage: "phone") { store.mediaVisible = true }
        .disabled(store.selected == nil || (store.busy && store.mediaCallID == nil))
        .accessibilityIdentifier("media.open")
    }
    .labelStyle(.titleAndIcon)
    .buttonStyle(ComposerActionStyle { finishTools(scope, choice: $0) })
    .controlSize(.regular)
    .font(.body)
    .focusSection()
    .onMoveCommand { scope.anchor?.move($0, in: scope) }
  }

  @ViewBuilder private var composerAttachments: some View {
    if store.attachmentBusy { ProgressView(appText("workspace.reading_attachments_5a2c0bbe7")).controlSize(.small).frame(maxWidth: .infinity, alignment: .leading) }
    if let chat = store.selected, store.pendingAttachment != nil || !store.queuedAttachments.isEmpty {
      ScrollView(.horizontal) {
        HStack(spacing: 6) {
          if let attachment = store.pendingAttachment {
            composerAttachment(attachment, chat: chat)
          }
          ForEach(store.queuedAttachments) { attachment in
            composerAttachment(attachment, chat: chat)
          }
        }
      }
      .frame(height: 40)
      .accessibilityIdentifier("attachment.pending.list")
    }
    if !store.attachmentError.isEmpty {
      HStack(alignment: .top) {
        Text(store.attachmentError).font(.caption).foregroundStyle(.orange).textSelection(.enabled)
        Spacer()
        if !store.attachmentsLoaded { Button(appText("extensions.reread_df7392cc9")) { store.reloadPendingAttachment() }.font(.caption) }
      }
    }
  }

  private func composerAttachment(_ attachment: ChatAttachment, chat: String) -> some View {
    HStack(spacing: 6) {
      Button { store.viewAttachment(attachment, chat: chat) } label: {
        Label {
          Text(attachment.name).lineLimit(1).truncationMode(.middle).frame(maxWidth: 144)
        } icon: {
          Image(systemName: attachment.format == "png" ? "photo" : "doc.text")
            .foregroundStyle(.secondary)
        }
        .contentShape(Rectangle())
      }
      .disabled(store.attachmentBusy)
      .help("\(attachment.name) · \(attachment.detail)")
      .accessibilityIdentifier("attachment.pending.preview")
      Button { store.removeAttachment(attachment) } label: {
        Image(systemName: "xmark").foregroundStyle(.secondary)
      }
      .help(appText("attachment_views.remove_pending_attachment_9c883601f"))
      .accessibilityLabel(appText("attachment_views.remove_pending_attachments_23cd24e84", "\(attachment.name)"))
      .disabled(attachment.id == store.pendingAttachment?.id ? !store.canEditAttachment : !store.canOrganizeDraftAttachments)
      .accessibilityIdentifier("attachment.remove")
    }
    .buttonStyle(.borderless)
    .font(.caption)
    .padding(.horizontal, 8)
    .frame(minHeight: 26)
    .background(Color.primary.opacity(0.05), in: RoundedRectangle(cornerRadius: 6))
  }

  private var composerFooter: some View {
    ComposerControlsLayout(alignLastTrailing: true, columnSpacing: compactComposerTools ? 6 : 14) {
      composerTools
      if store.profiles.isEmpty {
        Button {
          store.showSettings("模型", using: openSettings)
        } label: {
          Label { Text(appText("common.configure_model")) } icon: { NavigationSymbol(name: "cpu", slot: 16) }
            .frame(minHeight: 32).contentShape(Rectangle())
        }
        .buttonStyle(.plain)
        .accessibilityIdentifier("model.configure")
      } else {
        Group {
          if store.selectedChatBusy, let chat = store.selected, store.isChatRunning(chat) {
            DeferredChatModelPicker()
          } else {
            ChatModelPicker().disabled(
              store.selectedChatBusy || store.creatingChat || store.switchingModel || store.checkingConnection
                || store.configSaving || store.selectedChat?.active == true || store.selectedChatChanges != nil)
          }
        }.frame(minHeight: 32, alignment: .leading)
        ContextUsageButton().fixedSize().frame(minHeight: 32, alignment: .leading)
        if store.messages.contains(where: { $0.committedAttachments.contains { $0.format == "png" } }) || store.pendingAttachment?.format == "png" {
          Button(appText("workspace.picture_pass_4ef30808e")) { store.previewModelSwitch(to: store.profileID, allowSame: true) }
            .buttonStyle(.plain).font(.caption).disabled(store.selectedChatBusy || store.switchingModel || store.attachmentInteraction)
            .accessibilityIdentifier("model.imagePolicy")
        }
      }
      PermissionModePicker().fixedSize().frame(minHeight: 32)
      HStack(spacing: 8) {
        if store.selectedChatBusy || store.selectedFollowupsChecking {
          Button(store.selectedChatStopping ? appText("permission_mode_picker.stopping_8a99be840") : appText("common.stop"), action: store.stopSelectedChat)
            .buttonStyle(.bordered)
            .disabled(store.selectedChatStopping)
            .help(appText("workspace.stops_task_recoverable_cc58e0d08"))
            .accessibilityIdentifier("chat.stop")
        }
        Button(store.selectedChatBusy ? appText("workspace.queued_send_7fddd0df3") : appText("common.send"), action: store.send)
          .buttonStyle(.borderedProminent)
          .disabled(!store.canSendMessage || (!store.selectedChatBusy && store.selectedChatChanges != nil))
          .help(store.sendMessageHelp + "\n" + store.generalPreferences.sendKey.hint)
          .accessibilityIdentifier("chat.send")
      }.controlSize(.regular).fixedSize(horizontal: true, vertical: true)
        .frame(minHeight: 32, alignment: .trailing)
    }
    .font(.body).controlSize(.regular).buttonStyle(.borderless).menuStyle(.borderlessButton)
    // 以输入区实际可用宽度判断，侧栏和检查器都会占用窗口空间。只收起加号旁的说明，
    // 保留同一个菜单、辅助功能名称和完整的审批模式。更宽的内容仍允许按控件换行。
    .onGeometryChange(for: Bool.self) { $0.size.width < 560 } action: {
      compactComposerTools = $0
    }
    .transaction { $0.animation=nil }
  }
  private var isCompacting: Bool {
    store.compactingChat != nil && store.compactingChat == store.selected
  }

  private var showsCompactionIssue: Bool {
    store.route == "chat" && store.conversationPage == "chat" && store.compactionIssueChat != nil
      && store.compactionIssueChat == store.selected && !store.error.isEmpty
  }

  private var compactionIssue: some View {
    VStack(alignment: .leading, spacing: 12) {
      Label(store.compactionCancelled ? appText("workspace.decompressed_context_5d2cf9baa") : appText("workspace.context_compression_completed_622a92e2e"),
            systemImage: "exclamationmark.circle").font(.headline)
        .accessibilityIdentifier("chat.context.issue")
      Text(store.error).font(.callout).foregroundStyle(.secondary).textSelection(.enabled)
      HStack {
        if !store.compactionCancelled {
          if store.failedTurn?.chat == store.selected {
            Button(store.failedTurn?.expandContext == true ? appText("agent_turn_outcome.use_model_ceilings_continue_543fbffef") : appText("workspace.retry_compression_3c961d903"),
                   action: store.retryFailedTurn).accessibilityIdentifier("context.retry")
          }
        }
        Button(appText("workspace.compress_settings_b80281a51")) {
          store.showSettings("上下文压缩", using: openSettings)
        }
        Button(appText("workspace.close_hint_d301bc125"), action: store.dismissRunIssue).accessibilityIdentifier("context.return")
      }
    }.padding(16).frame(maxWidth: .infinity, alignment: .leading)
      .background(Color.secondary.opacity(0.07), in: RoundedRectangle(cornerRadius: 12))
  }

  private var showsFailedReply:Bool {
    store.failedTurn?.chat == store.selected && store.failedTurn != nil &&
      store.route == "chat" && store.conversationPage == "chat" && !store.error.isEmpty &&
      !showsCompactionIssue && !showsInlineRunIssue && !store.needsUnknownEffectReview
  }
  private var showsInlineRunIssue: Bool {
    store.route == "chat" && store.conversationPage == "chat" &&
      !store.selectedChatBusy && !store.canRecoverCredential && !store.hasTurnCredentialIssue &&
      store.turnOutcomes.contains {
        ($0.retryRun == store.failedTurn?.run && $0.retryRun != nil) ||
          store.canResumeInterruptedTurn($0) ||
          ($0.requiresRecovery == true && store.selectedChat?.active == true)
      }
  }
  private var failedReplyCard:some View {
    VStack(alignment:.leading,spacing:12) {
      Label(store.failedTurn?.expandContext == true ? appText("workspace.established_ceiling_reached_a9e594f1e") : appText("workspace.model_request_completed_605f1c75b"),
            systemImage:"exclamationmark.circle").font(.headline)
      Text(store.error).font(.callout).textSelection(.enabled)
      Text(store.failedTurn?.expandContext == true
           ? appText("workspace.maximum_available_15d5b68d0")
           : appText("workspace.information_submitted_kept_2ffc730b1")).foregroundStyle(.secondary)
      HStack {
        if store.canRecoverCredential {
          Button(appText("workspace.read_back_try_again_8995cc17b"), action: store.retryAfterCredentialFailure)
            .accessibilityIdentifier("chat.authorize-send")
        } else {
          Button(store.failedTurn?.expandContext == true ? appText("agent_turn_outcome.use_model_ceilings_continue_543fbffef") : appText("common.retry"),
                 action:store.retryFailedTurn).accessibilityIdentifier("chat.failure.retry")
        }
        if store.failedTurn?.expandContext != true {
          Button(appText("workspace.inspection_service_providers_9865aee34")){store.showSettings("服务商", using: openSettings)}
        }
      }.disabled(store.busy)
    }.padding(20).frame(maxWidth:.infinity,alignment:.leading)
      .background(Color.red.opacity(0.07),in:RoundedRectangle(cornerRadius:12))
  }
  private var errorBanner: some View {
    HStack(alignment: .top) {
      Image(systemName: "exclamationmark.triangle")
      Text(store.error).textSelection(.enabled).font(.callout)
      Spacer()
      if !store.selectedChatBusy {
        if store.error == WorkspaceStore.commandEnvironmentUnavailable
          || store.error == WorkspaceStore.commandEnvironmentSignatureUnavailable {
          Button(appText("workspace.open_command_execution_environ_3397328b6")) { store.showSettings("命令执行环境", using: openSettings) }
            .accessibilityIdentifier("chat.command-environment")
        }
        if store.canRecoverCredential {
          Button(appText("workspace.read_back_documents_fc566952a"), action: store.retryAfterCredentialFailure)
            .accessibilityIdentifier("chat.authorize-send")
          Button(appText("workspace.service_provider_settings_96981988b")) { store.showSettings("服务商", using: openSettings) }
        }
        if let failedTurn=store.failedTurn,failedTurn.chat==store.selected,!store.needsUnknownEffectReview,
           !store.turnOutcomes.contains(where: { $0.retryRun == failedTurn.run &&
             ($0.isPaused || $0.isRateLimit || $0.changedModel(store.profileID)) }) {
          Button(failedTurn.expandContext ? appText("agent_turn_outcome.use_model_ceilings_continue_543fbffef") : appText("common.retry"),action:store.retryFailedTurn)
          if !store.canRecoverCredential { Button(appText("workspace.inspection_service_providers_9865aee34")) { store.showSettings("服务商", using: openSettings) } }
        }
        if store.needsUnknownEffectReview {
          Button(appText("agent_turn_outcome.reconciliation_outstanding_res_ca9bff3b3")) { recoveryVisible = true }
            .accessibilityIdentifier("chat.failure.recovery")
        } else if store.selectedChat?.active == true {
          Button(appText("workspace.continue_round_44fa02e0e"), action: store.resume)
        }
        Button(action: store.dismissRunIssue) {
          Image(systemName: "xmark")
        }.buttonStyle(.plain).help(appText("workspace.dismiss_task_notice_e123acfca")).accessibilityLabel(appText("workspace.dismiss_task_notice_e123acfca"))
      }
    }.foregroundStyle(.secondary).padding(14).background(Color.orange.opacity(0.08)).padding(
      .horizontal, 32)
  }
  private var inspector: some View {
    VStack(alignment: .leading, spacing: 22) {
      HStack {
        Text(appText("file_history.document_changes_4d016b2f1")).fontWeight(.semibold)
        Spacer()
        Text(appText("workspace.chat_8656b5406")).font(.caption).foregroundStyle(.secondary)
      }
      ScrollView {
        VStack(alignment: .leading, spacing: 14) {
          ForEach(latestFileReceipts) { receipt in
            Button {
              if let chat = store.selected {
                store.selectedReceipt = FileReceiptSelection(id: receipt.id, chat: chat, origin: .inspector)
              }
            } label: {
              HStack(alignment: .top, spacing: 10) {
                Image(
                  systemName: receipt.operation == "restore_file"
                    ? "arrow.uturn.backward" : "doc.text"
                ).foregroundStyle(receipt.color)
                VStack(alignment: .leading, spacing: 5) {
                  Text(receipt.path).lineLimit(2)
                  Text(receipt.status).font(.caption).foregroundStyle(receipt.color)
                }
                Spacer(minLength: 0)
              }
            }.buttonStyle(.plain).accessibilityIdentifier("inspector.receipt.\(receipt.id)")
          }
          if store.receiptRows.isEmpty {
            Text(appText("workspace.pre_post_censorship_9cab6aca0")).font(.callout).foregroundStyle(.secondary)
          }
          Button(appText("workspace.all_files_d63c9986d")) { fileHistoryVisible = true }.accessibilityIdentifier(
            "inspector.fileHistory")
          if !store.receiptError.isEmpty {
            Text(store.receiptError).font(.caption).foregroundStyle(.orange)
          }
        }.frame(maxWidth: .infinity, alignment: .leading)
      }.frame(maxHeight: 280)
      Text(appText("workspace.additional_document_changes_re_7a9470e2c")).font(.caption).foregroundStyle(.secondary)
      Divider()
      Text(appText("workspace.job_fd42a4665")).fontWeight(.semibold)
      Text(store.selectedReviewID != nil ? appText("trajectory.waiting_confirmation_e47bea01c") : store.selectedChatBusy ? appText("workspace.requests_being_processed_80891538e") : appText("workspace.waiting_next_step_802d282b2"))
        .font(.callout).foregroundStyle(.secondary)
      Spacer()
      Text(appText("trajectory.context_6fc38ef36")).fontWeight(.semibold)
      Text(appText("workspace.records_kept_82f73ad75", "\(store.messages.count)")).font(.callout).foregroundStyle(.secondary)
      Text(appText("workspace.toggle_model_keep_73b233b99")).font(.caption).foregroundStyle(.secondary)
      Button(appText("model_switch.model_settings_9ef24b784")) {
        store.showSettings("模型", using: openSettings)
      }
      .buttonStyle(.plain).foregroundStyle(.blue).accessibilityIdentifier(
        "inspector.modelSettings")
    }.padding(24).frame(maxHeight: .infinity, alignment: .top).onAppear { store.reloadReceipts() }
  }
  private var latestFileReceipts: [FileReceipt] {
    var seen = Set<String>()
    return Array(store.receiptRows.filter { seen.insert($0.path).inserted }.prefix(8))
  }
  @State private var grantResultText: ToolGrantReceipt?
  private var grantsPanel: some View {
    VStack(alignment: .leading, spacing: 20) {
      HStack {
        Text(appText("workspace.chat_authorization_ccb7559f8")).font(.title2.weight(.semibold))
        Spacer()
        Button(appText("common.done")) { grantsVisible = false }
      }
      Text(appText("workspace.authorization_valid_only_b6b103aed")).foregroundStyle(.secondary)
      if let chat = store.selected, store.isChatRunning(chat) {
        Button(appText("workspace.stop_call_11f440ff0"), role: .destructive) { store.stopChatRun(chat) }
          .accessibilityIdentifier("grant.stop-current-chat")
      }
      ScrollView {
        VStack(alignment:.leading,spacing:14) {
          PlatformGrantList(chat:store.selected ?? "")
          if store.currentGrants.isEmpty && !store.grantsLoading {
            ContentUnavailableView(appText("workspace.tool_authorization_records_yet_25d4c2152"),systemImage:"lock.shield",
              description:Text(appText("workspace.tool_authorization_803e1d62f"))).frame(maxWidth:.infinity)
          }
          ForEach(store.currentGrants) { g in
            GroupBox {
              VStack(alignment:.leading,spacing:8) {
                HStack {Text(g.tool).fontWeight(.semibold);Spacer();Text(grantStatus(g)).foregroundStyle(.secondary)}
                ToolGrantObservationView(grant: g)
                Text(g.arguments).font(.system(.callout, design: .monospaced)).textSelection(.enabled)
                HStack {
                  Text(g.date,format:.dateTime)
                  Spacer()
                  if g.allowed,g.decided>0 {
                    if g.ended>0 {Text(appText("grant.authorized_duration_seconds_a06ac810a", "\(max(0,g.ended-g.decided))"))}
                    else {Text(Date(timeIntervalSince1970:Double(g.decided)),style:.timer)}
                  }
                }.font(.caption).foregroundStyle(.secondary)
                HStack {
                  Text(appText("workspace.confirm_waiting_seconds_610370124", "\(String(format:"%.1f",Double(g.waitMs)/1000))")).font(.caption).foregroundStyle(.secondary)
                  Spacer()
                  Button(g.status == "issued_once" ? appText("workspace.undo_call_27a116e85"):appText("grant.check_undo_status_716f1ab2a")) {store.revokeGrant(g) { grantResultText = $0 }}.disabled(g.recordID == nil)
                }
              }.padding(8)
            }
          }
          if let id = store.grantOlderCursor {
            Button(appText("grant.loading_earlier_records_5164b0352")) { store.reloadGrants(before: id) }
              .disabled(store.grantsLoading)
          }
        }
      }

    }.padding(24).frame(width: 760, height: 560).onAppear {
      store.reloadGrants()
    }.grantResult($grantResultText).onChange(of: store.busy) { _, _ in store.reloadGrants() }
  }
  private var skillSuggestionSource: SkillDraftSuggestion? {
    guard store.generalPreferences.suggestSkillDrafts, store.route == "chat", !store.busy,
          !store.messagesLoading, let chat = store.selected, let reply = store.messages.last,
          reply.role == "assistant", let sequence = reply.sequence, let hash = reply.sourceHash else { return nil }
    return SkillDraftSuggestion(chat: chat, sequence: sequence, sourceHash: hash)
  }

  private func refreshSkillSuggestion(_ source: SkillDraftSuggestion?) {
    suggestedSkill = nil
    guard let source else { return }
    store.findSkillDraftSuggestion(chat: source.chat) { suggestion in
      if skillSuggestionSource == source, suggestion?.matches(source) == true { suggestedSkill = suggestion }
    }
  }

  @ViewBuilder
  private func skillDraftAction(for message: Message, inHeader: Bool = false) -> some View {
    if message.role == "assistant", !message.content.isEmpty, !store.busy,
       let chat = store.selected, let sequence = message.sequence, let hash = message.sourceHash {
      let source = SkillDraftSuggestion(chat: chat, sequence: sequence, sourceHash: hash)
      let turnHash = suggestedSkill?.matches(source) == true && skillSuggestionSource == source
        ? suggestedSkill?.turnHash : nil
      let suggested = turnHash != nil
      let label = suggested ? appText("workspace.suggests_create_skill_draft_bd28f88f6") : appText("workspace.create_skill_draft_8fd10f3cc")
      let action = Button {
        guard store.selected == chat, !store.busy, !suggested || skillSuggestionSource == source else { return }
        if suggested { suggestedSkill = nil }
        store.openSkillDraft(chat: chat, sequence: sequence, hash: hash, suggestionTurnHash: turnHash) { draft in
          if store.selected == chat {
            if suggestedSkill?.matches(source) == true { suggestedSkill = nil }
            skillDraft = draft
          }
        }
      } label: {
        Label(label, systemImage: "doc.badge.plus")
      }
      if inHeader && !suggested {
        action.labelStyle(.iconOnly).buttonStyle(.borderless)
          .help(label)
          .accessibilityIdentifier("chat.skillDraft.\(sequence)")
      } else {
        action.accessibilityIdentifier(suggested ? "chat.skillDraftSuggestion" : "chat.skillDraft.\(sequence)")
      }
    }
  }

  @MainActor
  private var conversationPageSelection: Binding<String?> {
    let chat = store.selected
    let epoch = store.identityEpoch
    return Binding(
      get: { filePageVisible || store.conversationPage == "tools" ? nil : store.conversationPage },
      set: { page in
        guard let page, filePageVisible || page != store.conversationPage else {
          pageTransition.cancel()
          return
        }
        pageTransition.schedule {
          guard !store.terminating, store.identityEpoch == epoch, store.selected == chat, store.route == "chat",
                filePageVisible || page != store.conversationPage else { return }
          closeFilePages()
          if page == "trajectory" {
            store.trajectoryRunFocus = nil
            store.trajectoryCallFocus = nil
          }
          store.conversationPage = page
        }
      })
  }

  private var sidebarList: some View {
    WorkspaceSidebarList(selection: Binding(get: { sidebarSelection }, set: { queueSidebarSelection($0) })) {
      Section {
        Button {
          store.newChat()
        } label: {
          SidebarNavigationLabel(appText("common.new_chat"), symbol: "plus", emphasized: true)
        }.buttonStyle(.plain).foregroundStyle(.primary).help(appText("workspace.new_chat_08d90be0b")).accessibilityIdentifier("chat.new")
          .disabled(!store.canNavigateChats)
        Button {
          store.route = "search"
        } label: {
          SidebarNavigationLabel(appText("workspace.search_44ce7ae90"), symbol: "magnifyingglass")
        }.buttonStyle(.plain).foregroundStyle(.primary).help(appText("workspace.search_chat_records_2fa31f078")).accessibilityIdentifier("chat.search")
          .disabled(!store.canNavigateChats)
        Button {
          showChatBatch()
        } label: {
          SidebarNavigationLabel(appText("chat_batch.manage"), symbol: "checklist")
        }.buttonStyle(.plain).help(appText("chat_batch.manage")).accessibilityIdentifier("chat.manage")
          .disabled(!store.chatCatalogLoaded || store.workspaceTransitioning)
        Button(action: store.browseProjects) {
          SidebarNavigationLabel(appText("common.project"), symbol: "folder")
        }
        .buttonStyle(.plain).foregroundStyle(.primary).help(appText("workspace.browse_items_workspaces_8efd08099")).accessibilityIdentifier("project.list")
        .disabled(!store.canBrowseProjects)
        Button { store.route = "agents"; store.reloadAgentJobs() } label: {
          SidebarNavigationLabel(appText("agent_collaboration.agent_collaboration_45385d778"), symbol: "person.2")
        }.buttonStyle(.plain).help(appText("workspace.view_agent_collaboration_tasks_1b92052c3")).accessibilityIdentifier("agents.open")
        Button { store.openToolRecords(global: true) } label: {
          SidebarNavigationLabel(appText("agent_collaboration.tool_recording_b2c89324c"), symbol: "wrench.and.screwdriver")
        }.buttonStyle(.plain).help(appText("workspace.view_all_chat_tool_logs_d16966f0f")).accessibilityIdentifier("tools.sidebar")
          .disabled(store.busy)
      }
    } catalog: {
      if !store.pluginPages.filter({$0.contribution.kind == "sidebar"}).isEmpty {
        Section(appText("settings.plugins")) {ForEach(store.pluginPages.filter {$0.contribution.kind == "sidebar"}) {page in
          Button { openSidebarItem(.plugin(page.id)) } label: {
            SidebarNavigationLabel(page.contribution.title ?? page.package, symbol: "puzzlepiece.extension")
          }.tag(SidebarItem.plugin(page.id)).accessibilityIdentifier("plugin.page."+page.package)
        }}.disabled(store.busy)
      }
      if store.chats.contains(where: { $0.pinned && !$0.archived }) {
        Section(appText("workspace.pinned_heading")) {
          sidebarChats(store.chats.filter { $0.pinned && !$0.archived }, group: "pinned", pinned: true)
        }
      }
      if store.configurationReady {
        Section {
          SidebarSectionHeader(title:appText("common.project"),manage:store.browseProjects,add:store.addProject,
            canAdd: !store.busy)
            .frame(maxWidth:.infinity,minHeight:30).disabled(!store.canBrowseProjects)
            .listRowInsets(EdgeInsets(top:0,leading:0,bottom:0,trailing:0))
            .accessibilityElement(children:.contain)
          ForEach(store.projects) { project in
            ProjectSidebarHeader(project: project, selected: sidebarSelection == .project(project.id),
              navigationEnabled: store.canBrowseProjects, actionsEnabled: !store.busy,
              removeEnabled: !store.projectHasRunningChats(project.id),
              expand: { store.toggleProjectExpansion(project.id) },
              properties: { store.editProject(project) },
              open: { openSidebarItem(.project(project.id)) },
              remove: { store.removeProject(project) })
              .frame(maxWidth: .infinity, minHeight: 28)
              .tag(SidebarItem.project(project.id))
            if project.expanded {
              Button { store.newChat(workspace: project.path) } label: {
                Text(appText("common.new_chat")).frame(maxWidth: .infinity, alignment: .leading).contentShape(Rectangle())
              }.padding(.leading, 18).disabled(!store.canNavigateChats || !project.available || store.projectHasRunningChats(project.id))
                .accessibilityIdentifier("project.new.\(project.id)")
              sidebarChats(store.chats.filter { $0.project == project.id && !$0.archived },
                           group: "project." + project.id, indent: 18)
            }
          }
        }
      }
      if store.chats.contains(where: { $0.project.isEmpty && !$0.archived && !$0.pinned }) {
        Section(appText("workspace.recent_chats_0a2fd6939")) {
          sidebarChats(store.chats.filter { $0.project.isEmpty && !$0.archived && !$0.pinned }, group: "recent")
        }
      }
      if store.projects.isEmpty && !store.chats.contains(where: { !$0.archived }) {
        Text(appText("workspace.project_chat_139857887")).font(.caption).foregroundStyle(.secondary).padding(.top, 18)
      }
    }.listStyle(.sidebar).scrollContentBackground(.hidden).buttonStyle(.plain)
      .font(.body).disabled(!store.canNavigateChats || store.creatingChat || store.switchingModel || store.workspacePlanning || store.workspaceSaving || store.attachmentInteraction)
  }

  // 每组各自展开。保留选中、待处理和运行行，列表更新后始终沿用原会话标识。
  @ViewBuilder
  private func sidebarChats(_ chats: [Chat], group: String, indent: CGFloat = 0, pinned: Bool = false) -> some View {
    let expanded = expandedChatGroups.contains(group)
    let recent = 6
    let visible = chats.prefix(recent) + chats.dropFirst(recent).filter {
      $0.id == store.selected || $0.active || store.isChatRunning($0.id)
    }
    let remaining = chats.count - visible.count
    ForEach(expanded ? chats : Array(visible)) { chat in
      chatRow(chat, pinned: pinned).padding(.leading, indent)
    }
    if remaining > 0 {
      let epoch = store.identityEpoch
      Button {
        DispatchQueue.main.async {
          guard store.identityEpoch == epoch, !store.terminating else { return }
          if expanded { expandedChatGroups.remove(group) } else { expandedChatGroups.insert(group) }
        }
      } label: {
        Label(expanded ? appText("chat_batch.less") : appText("chat_batch.more", "\(remaining)"),
              systemImage: expanded ? "chevron.up" : "chevron.down")
          .font(.callout).foregroundStyle(.secondary)
          .frame(maxWidth: .infinity, alignment: .leading).contentShape(Rectangle())
      }
      .buttonStyle(.plain).padding(.leading, indent)
      .accessibilityIdentifier((expanded ? "sidebar.less." : "sidebar.more.") + group)
    }
  }

  private func showChatBatch(_ chat: Chat? = nil) {
    let epoch = store.identityEpoch
    DispatchQueue.main.async {
      guard store.identityEpoch == epoch, !store.workspaceTransitioning, store.chatCatalogLoaded else { return }
      chatBatch = ChatBatchScope(epoch: epoch, project: chat?.project, initial: chat)
    }
  }

  private var sidebarSelection: SidebarItem? {
    switch store.route {
    case "plugin": return .plugin(store.pluginPageID)
    case "project", "projectSettings": return store.selectedProject.map(SidebarItem.project)
    case "chat":
      guard let id = store.selected, let chat = store.chats.first(where: { $0.id == id && !$0.archived })
      else { return nil }
      if chat.pinned {
        let inProject = selectedProjectChat == id && store.configurationReady &&
          store.projects.contains { $0.id == chat.project && $0.expanded }
        if !inProject { return .pinned(id) }
      }
      return .chat(id)
    default: return nil
    }
  }

  @MainActor
  private func queueSidebarSelection(_ value: SidebarItem?) {
    guard let value, value != sidebarSelection else { return }
    let epoch = store.identityEpoch
    // 列表更新行时也会触发绑定，推迟导航并复核身份。
    DispatchQueue.main.async {
      guard store.identityEpoch == epoch, value != sidebarSelection else { return }
      openSidebarItem(value)
    }
  }

  @MainActor
  private func openSidebarItem(_ value: SidebarItem) {
    switch value {
    case .project(let id):
      guard store.canBrowseProjects,
        let project = store.projects.first(where: { $0.id == id }) else { return }
      closeFilePages()
      store.openProject(project)
    case .plugin(let id):
      guard !store.busy, store.pluginPages.contains(where: {
        $0.id == id && $0.contribution.kind == "sidebar"
      }) else { return }
      closeFilePages()
      if store.pluginPageID != id { store.pluginPageID = id }
      if store.route != "plugin" { store.route = "plugin" }
    case .pinned(let id), .chat(let id):
      guard store.openChat(id) else { return }
      selectedProjectChat = value == .chat(id) ? id : nil
      closeFilePages()
    }
  }

  private func closeFilePages() {
    if fileHistoryVisible { fileHistoryVisible = false }
    if store.selectedReceipt != nil { store.selectedReceipt = nil }
  }

  private func chatRow(_ chat: Chat, pinned: Bool = false) -> some View {
    let row: SidebarItem = pinned ? .pinned(chat.id) : .chat(chat.id)
    let prefix = chat.pinned && !pinned ? "project.chat." : "chat.row."
    return Button {
      openSidebarItem(row)
    } label: {
      SidebarChatLabel(
        chat: chat, project: store.projects.first(where: { $0.id == chat.project })?.name,
        running: store.isChatRunning(chat.id), awaitingReview: store.pendingReviewID(for: chat.id) != nil)
    }.buttonStyle(.plain).tag(row).accessibilityIdentifier(prefix + chat.id)
      .contextMenu {
        Button(appText("catalog.rename_ec4cd05f5")) { store.renameChat(chat) }
        Button(chat.pinned ? appText("project_views.untop_c92179b74") : appText("project_views.top_173f88d28")) {
          store.updateChat(chat, field: "pinned", value: !chat.pinned)
        }
        Button(appText("project_views.archive_5292ab1a3")) { store.updateChat(chat, field: "archived", value: true) }
        moveMenu(chat)
        Button(appText("chat_batch.manage")) { showChatBatch(chat) }
        Button(appText("project_views.delete_chat_159f97e25"), role: .destructive) { store.removeChat(chat) }
      }
  }
  private func moveMenu(_ chat: Chat) -> some View {
    Menu(appText("workspace.move_f3d717f55")) {
      Button(appText("agent_collaboration.normal_chat_3a7d27ba0")) { store.updateChat(chat, field: "project", value: "") }
      ForEach(store.projects) { project in
        Button(project.name) { store.updateChat(chat, field: "project", value: project.id) }
          .disabled(project.id == chat.project || !project.available)
      }
    }
  }
}

// Keep stateful menus and sheets mounted while their controls wrap.
struct ComposerControlsLayout: Layout {
  var alignLastTrailing = false
  var columnSpacing: CGFloat = 14
  private let rowSpacing: CGFloat = 10

  private struct Item {
    let index: Int
    let size: CGSize
  }

  private func items(_ subviews: Subviews, maxWidth: CGFloat = .infinity) -> [Item] {
    subviews.enumerated().map { index, subview in
      let ideal = subview.sizeThatFits(.unspecified)
      guard ideal.width > maxWidth else { return Item(index:index,size:CGSize(width:ideal.width,height:max(32,ideal.height))) }
      let fitted = subview.sizeThatFits(ProposedViewSize(width: maxWidth, height: nil))
      return Item(index:index,size:CGSize(width:maxWidth,height:max(32,fitted.height)))
    }
  }

  private func rows(width: CGFloat, items: [Item]) -> [[Item]] {
    var rows: [[Item]] = []
    var row: [Item] = []
    var occupied: CGFloat = 0
    for item in items {
      if !row.isEmpty && occupied + columnSpacing + item.size.width > width {
        rows.append(row)
        row = []
        occupied = 0
      }
      occupied += (row.isEmpty ? 0 : columnSpacing) + item.size.width
      row.append(item)
    }
    if !row.isEmpty { rows.append(row) }
    return rows
  }

  func sizeThatFits(proposal: ProposedViewSize, subviews: Subviews, cache: inout ()) -> CGSize {
    let offered = proposal.width ?? .infinity
    let measurements = items(subviews, maxWidth: offered)
    let width = offered.isFinite ? offered : measurements.reduce(CGFloat.zero) { $0 + $1.size.width }
      + CGFloat(max(0, measurements.count - 1)) * columnSpacing
    let rows = rows(width: width, items: measurements)
    let height = rows.reduce(CGFloat.zero) { $0 + ($1.map(\.size.height).max() ?? 0) }
    return CGSize(width: width, height: height + CGFloat(max(0, rows.count - 1)) * rowSpacing)
  }

  func placeSubviews(in bounds: CGRect, proposal: ProposedViewSize, subviews: Subviews, cache: inout ()) {
    var y = bounds.minY
    for row in rows(width: bounds.width, items: items(subviews, maxWidth: bounds.width)) {
      let height = row.map(\.size.height).max() ?? 0
      var x = bounds.minX
      for item in row {
        if alignLastTrailing && item.index == subviews.count - 1 { x = bounds.maxX - item.size.width }
        // 原生按钮可能不接受建议高度，按实际尺寸的中线对齐，换行时也保持一致。
        subviews[item.index].place(at: CGPoint(x: x, y: y + height / 2),
                                   anchor: .leading, proposal: ProposedViewSize(item.size))
        x += item.size.width + columnSpacing
      }
      y += height + rowSpacing
    }
  }
}

struct NavigationSymbol: View {
  let name: String
  var slot: CGFloat = 20

  private var drawingWidth: CGFloat {
    switch name {
    case "folder", "person.2", "sidebar.right": 18
    default: 14
    }
  }

  var body: some View {
    Image(systemName: name)
      .resizable()
      .scaledToFit()
      .frame(maxWidth: min(drawingWidth, slot), maxHeight: name == "plus" ? 12 : 14)
      .frame(width: slot, height: slot)
  }
}

private struct ToolbarNavigationLabel: View {
  let title: String
  let symbol: String
  var slot: CGFloat = 20

  var body: some View {
    Label {
      Text(title)
    } icon: {
      Image(systemName: symbol).frame(width: slot, height: slot).accessibilityLabel(title)
    }
    .labelStyle(.iconOnly)
    .accessibilityLabel(title)
  }
}

private struct SidebarNavigationLabel: View {
  let title: String
  let symbol: String
  let emphasized: Bool

  init(_ title: String, symbol: String, emphasized: Bool = false) {
    self.title = title
    self.symbol = symbol
    self.emphasized = emphasized
  }

  var body: some View {
    HStack(spacing: 8) {
      Image(systemName: symbol).font(.body).frame(width: 20).accessibilityHidden(true)
      Text(title).font(emphasized ? .headline : .body)
        .lineLimit(1)
    }.frame(maxWidth: .infinity, minHeight: 24, alignment: .leading)
      .contentShape(Rectangle())
  }
}

private let workspaceContentInset: CGFloat = 24

extension View {
  func chatContentColumn() -> some View {
    frame(maxWidth: 800).padding(.horizontal, workspaceContentInset).frame(maxWidth: .infinity)
  }
}

private struct HistorySearchView: View {
  @EnvironmentObject var store: WorkspaceStore
  @Environment(\.openSettings) private var openSettings
  @FocusState private var focused: Bool
  @State private var preview: SearchHit?
  @State private var excerpt: [SourceLine] = []
  @State private var previewError = ""
  @State private var loadingSource = false
  @State private var sourceRequest = UUID()

  private var previewChatAvailable: Bool {
    guard let preview else { return false }
    return store.chats.contains { $0.id == preview.chat }
  }

  private struct SourceLine: Decodable {
    let sequence: Int
    let role: String
    let text: String
    let time: Int64?
  }

  var body: some View {
    Group {
      if let hit = preview, previewChatAvailable { sourcePage(hit) } else { results }
    }
    .padding(.horizontal, workspaceContentInset).padding(.vertical, 24)
    .frame(maxWidth: .infinity, maxHeight: .infinity, alignment: .topLeading)
    .background(store.themeBackground)
    .onChange(of: previewChatAvailable) { _, available in
      if !available { closeSource() }
    }
  }

  private func closeSource() {
    sourceRequest = UUID()
    preview = nil
    excerpt = []
    previewError = ""
    loadingSource = false
  }

  private func scope(_ hit: SearchHit) -> String {
    let project = store.chats.first { $0.id == hit.chat }?.project
    return store.projects.first { $0.id == project }?.name ?? appText("agent_collaboration.normal_chat_3a7d27ba0")
  }

  private func speaker(_ role: String) -> String {
    switch role {
    case "user": return store.currentIdentity?.interfaceName ?? appText("common.user")
    case "assistant": return appText("common.assistant")
    case "tool": return appText("tool_records.tools_5ca6730d4")
    default: return role
    }
  }

  private func timestamp(_ time: Int64?) -> String? {
    guard let time else { return nil }
    return Date(timeIntervalSince1970: Double(time) / 1000).formatted(date: .abbreviated, time: .shortened)
  }

  private func readSource(_ hit: SearchHit, open: Bool = false) {
    let request = UUID()
    let generation = store.historySearchGeneration
    sourceRequest = request
    loadingSource = true
    previewError = ""
    var args: [String: Any] = ["op": "index.source", "chat": hit.chat, "sequence": hit.sequence,
                               "text": hit.text, "role": hit.role]
    if !store.searchProject.isEmpty { args["project"] = store.searchProject }
    if let time = hit.time { args["time"] = time }
    store.workspaceRequest(args, as: [SourceLine].self) { reply in
      guard store.historySearchGeneration == generation, preview?.id == hit.id,
        previewChatAvailable, sourceRequest == request else { return }
      loadingSource = false
      guard reply.ok, let lines = reply.data, lines.contains(where: { $0.sequence == hit.sequence }) else {
        excerpt = []
        previewError = reply.error == "source_changed" ? appText("workspace.original_text_changed_deleted_go_ef2b26a8c") : appText("workspace.couldnt_load_original_chat_text_27d53f8fd")
        return
      }
      excerpt = lines
      if open { _ = store.openChat(hit.chat, sequence: hit.sequence) }
    }
  }

  private func sourcePage(_ hit: SearchHit) -> some View {
    ScrollView {
      VStack(alignment: .leading, spacing: 18) {
        Button(action: closeSource) { Label(appText("workspace.return_search_result_57181d724"), systemImage: "chevron.left") }
          .buttonStyle(.borderless).accessibilityIdentifier("search.return")
        Text(appText("workspace.what_says_72bd942d2")).font(.title2.bold())
        Text([store.chats.first { $0.id == hit.chat }?.title, scope(hit), store.currentIdentity?.interfaceName]
          .compactMap { $0 }.joined(separator: " · ")).foregroundStyle(.secondary)
        if !previewError.isEmpty {
          Label(previewError, systemImage: "exclamationmark.triangle").foregroundStyle(.secondary)
        } else if loadingSource && excerpt.isEmpty {
          ProgressView(appText("workspace.reading_original_4e8dbea41"))
        }
        ForEach(excerpt, id: \.sequence) { line in
          VStack(alignment: .leading, spacing: 14) {
            Text([timestamp(line.time), speaker(line.role), line.sequence == hit.sequence ? appText("workspace.hit_original_f9bbebaf0") : (line.sequence > hit.sequence ? appText("workspace.follow_up_449fef54a") : appText("workspace.previous_8a41d0a12"))]
              .compactMap { $0 }.joined(separator: " · "))
              .font(.subheadline.weight(.semibold)).foregroundStyle(line.sequence == hit.sequence ? Color.accentColor : .secondary)
            Text(line.text).font(.body).textSelection(.enabled).fixedSize(horizontal: false, vertical: true)
          }.padding(20).frame(maxWidth: .infinity, minHeight: 100, alignment: .leading)
            .background(store.themeSurface, in: RoundedRectangle(cornerRadius: 12))
        }
        if !excerpt.isEmpty {
          Text(appText("workspace.here_see_4859a3054"))
            .padding(18).frame(maxWidth: .infinity, alignment: .leading)
            .background(Color.accentColor.opacity(0.08), in: RoundedRectangle(cornerRadius: 10))
        }
        Button(appText("workspace.open_chat_82a31ea8b")) { readSource(hit, open: true) }.buttonStyle(.borderedProminent)
          .controlSize(.large).disabled(excerpt.isEmpty || loadingSource || !store.canNavigateChats || store.workspaceTransitioning)
          .accessibilityIdentifier("search.open-chat")
      }.frame(maxWidth: .infinity, alignment: .leading)
    }
  }

  private var results: some View {
    VStack(alignment: .leading, spacing: 16) {
      HStack(spacing: 12) {
        Image(systemName: "magnifyingglass").foregroundStyle(.secondary)
        TextField(appText("workspace.find_old_chats_one_a8766eefe"), text: $store.search)
          .textFieldStyle(.plain).onSubmit(store.find).focused($focused)
          .accessibilityIdentifier("search.input")
        Button(appText("workspace.search_44ce7ae90"), action: store.find).buttonStyle(.borderedProminent).controlSize(.large)
          .disabled(!store.canNavigateChats || store.search.trimmingCharacters(in: .whitespacesAndNewlines).isEmpty)
          .accessibilityIdentifier("search.submit")
      }.padding(.horizontal, 14).frame(minHeight: 46)
        .background(store.themeSurface, in: RoundedRectangle(cornerRadius: 10))
      HStack(spacing: 12) {
        Label(store.currentIdentity?.interfaceName ?? appText("skills.identity_febfae60a"), systemImage: "person.crop.circle")
        Picker(appText("common.project"), selection: $store.searchProject) {
          Text(appText("workspace.all_items_c7a4e66eb")).tag("")
          ForEach(store.projects) { Text($0.name).tag($0.id) }
        }.labelsHidden().fixedSize().accessibilityIdentifier("search.project")
        Picker(appText("tool_records.time_8b6ff4985"), selection: $store.searchDays) {
          Text(appText("workspace.time_limit_12edbc421")).tag(0); Text(appText("workspace.last_seven_days_7077c7409")).tag(7); Text(appText("workspace.last_days_503c579cd")).tag(30)
        }.labelsHidden().fixedSize().accessibilityIdentifier("search.time")
        Spacer()
        Button(appText("workspace.retrieval_settings_5d6e8bf9f")) { store.showSettings("聊天检索", using: openSettings) }.buttonStyle(.borderless)
      }
      if let pending = store.indexStatus?.pending, pending > 0 {
        Text(appText("workspace.new_elements_paragraph_fccac7d08", "\(pending)")).padding(14)
          .frame(maxWidth: .infinity, alignment: .leading)
          .background(Color.accentColor.opacity(0.08), in: RoundedRectangle(cornerRadius: 9))
      }
      HStack {
        Text(appText("workspace.matching_phrases_phrases_aa1d5ecbd")).font(.headline)
        Spacer()
        Text(appText("workspace.local_semantic_search_started_036aa2712")).font(.caption).foregroundStyle(.secondary)
      }
      if let error = store.searchFailure {
        Label(error, systemImage: "exclamationmark.triangle")
      } else if store.searchedQuery != nil && store.hits.isEmpty {
        VStack(spacing: 14) {
          Label(appText("workspace.related_chats_found_603b10b19"), systemImage: "magnifyingglass").font(.headline)
          Text(appText("workspace.try_other_keywords_remove_85960e74c")).foregroundStyle(.secondary)
          if !store.searchProject.isEmpty || store.searchDays != 0 {
            Button(appText("grant.clear_filter_657d9cbf4")) { store.searchProject = ""; store.searchDays = 0 }
              .accessibilityIdentifier("search.clear-filters")
          } else {
            Button(appText("workspace.modify_keyword_65821910c")) { focused = true }
          }
        }.padding(24).frame(maxWidth: .infinity, minHeight: 170)
          .background(store.themeSurface, in: RoundedRectangle(cornerRadius: 11))
        if let project = store.projects.first(where: { $0.id == store.searchProject }),
           !store.chats.contains(where: { $0.project == project.id && !$0.archived }) {
          VStack(alignment: .leading, spacing: 12) {
            Text(project.name).font(.headline)
            Text(appText("workspace.project_spoken_d28e13031")).foregroundStyle(.secondary)
            Button(appText("workspace.start_chat_b263cff27")) { store.newChat(workspace: project.path) }.disabled(!project.available)
          }.padding(24).frame(maxWidth: .infinity, alignment: .leading)
            .background(store.themeSurface, in: RoundedRectangle(cornerRadius: 11))
        }
      } else {
        ScrollView {
          LazyVStack(alignment: .leading, spacing: 14) {
            ForEach(store.hits) { hit in
              VStack(alignment: .leading, spacing: 8) {
                Text(store.chats.first { $0.id == hit.chat }?.title ?? appText("workspace.chat_record_b790c050c")).font(.headline)
                Text([scope(hit), speaker(hit.role), timestamp(hit.time)].compactMap { $0 }.joined(separator: " · "))
                  .font(.subheadline).foregroundStyle(.secondary)
                Text(hit.text).lineLimit(4).textSelection(.enabled)
                HStack {
                  if !hit.matchedTerms.isEmpty {
                    Text(appText("workspace.match_c8013bbbc") + hit.matchedTerms.joined(separator: appText("common.list_separator")))
                      .font(.caption).foregroundStyle(.secondary).lineLimit(2)
                  }
                  Spacer()
                  Button(appText("workspace.view_original_74eea225a")) {
                    preview = hit
                    excerpt = []
                    readSource(hit)
                  }.disabled(!store.canNavigateChats || store.creatingChat || store.switchingModel)
                    .accessibilityIdentifier("search.source.\(hit.id)")
                }
              }.padding(18).frame(maxWidth: .infinity, alignment: .leading)
                .background(store.themeSurface, in: RoundedRectangle(cornerRadius: 11))
            }
          }
        }
      }
      Spacer(minLength: 0)
      Text(appText("workspace.found_different_formulation_73e48d706")).font(.caption).foregroundStyle(.secondary)
    }.onAppear { focused = true; store.reloadIndexStatus() }
      .onChange(of: store.searchProject) { _, _ in refreshFilter() }
      .onChange(of: store.searchDays) { _, _ in refreshFilter() }
  }

  private func refreshFilter() {
    store.hits = []
    store.searchedQuery = nil
    store.searchFailure = nil
    if !store.search.isEmpty { store.find() }
  }
}
