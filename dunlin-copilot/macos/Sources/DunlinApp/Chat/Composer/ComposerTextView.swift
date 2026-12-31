import AppKit
import SwiftUI

// NSTextInputClient remains responsible for marked text and candidate selection.
// Return is intercepted before interpretation only when no IME composition exists.
private final class ChatInputTextView: NSTextView {
  var placeholder = "" {
    didSet { if placeholder != oldValue { needsDisplay = true } }
  }
  var sendKey: ChatSendKey = .returnKey
  var canSubmit = false
  var submit: () -> Void = {}
  var pastePNG: (Data) -> Void = { _ in }
  var unsupportedImage: () -> Void = {}
  var dropFiles: ([NSItemProvider]) -> Bool = { _ in false }
  override func draw(_ dirtyRect: NSRect) {
    super.draw(dirtyRect)
    guard string.isEmpty, !hasMarkedText(), let font else { return }
    let origin = textContainerOrigin
    let padding = textContainer?.lineFragmentPadding ?? 0
    (placeholder as NSString).draw(
      at: NSPoint(x: origin.x + padding, y: origin.y),
      withAttributes: [.font: font, .foregroundColor: NSColor.placeholderTextColor])
  }

  private func hasFileDrop(_ sender: NSDraggingInfo) -> Bool {
    sender.draggingPasteboard.availableType(from: [.fileURL]) != nil
  }
  override func draggingEntered(_ sender: NSDraggingInfo) -> NSDragOperation {
    if hasFileDrop(sender) { return isEditable ? .copy : [] }
    return super.draggingEntered(sender)
  }
  override func draggingUpdated(_ sender: NSDraggingInfo) -> NSDragOperation {
    if hasFileDrop(sender) { return isEditable ? .copy : [] }
    return super.draggingUpdated(sender)
  }
  override func prepareForDragOperation(_ sender: NSDraggingInfo) -> Bool {
    if hasFileDrop(sender) { return isEditable }
    return super.prepareForDragOperation(sender)
  }
  override func performDragOperation(_ sender: NSDraggingInfo) -> Bool {
    if hasFileDrop(sender) {
      guard isEditable,
        let urls = sender.draggingPasteboard.readObjects(forClasses: [NSURL.self],
          options: [.urlReadingFileURLsOnly: true]) as? [URL], !urls.isEmpty else { return false }
      // NSTextView's default inserts paths at the caret without a separator.
      // Route native Finder drops through the same bounded, generation-checked
      // store operation as SwiftUI drops; never fall back to replacing text.
      return dropFiles(urls.map { NSItemProvider(object: $0 as NSURL) })
    }
    return super.performDragOperation(sender)
  }
  override func paste(_ sender: Any?) {
    guard isEditable else { return }
    let board = NSPasteboard.general
    if let bytes = board.data(forType: .png) { pastePNG(bytes); return }
    if board.availableType(from: [.tiff]) != nil, board.string(forType: .string) == nil {
      unsupportedImage(); return
    }
    super.paste(sender)
  }
  override func keyDown(with event: NSEvent) {
    if event.keyCode == 36 || event.keyCode == 76 {
      let flags = event.modifierFlags
      var modifiers: ComposerModifiers = []
      if flags.contains(.shift) { modifiers.insert(.shift) }
      if flags.contains(.command) { modifiers.insert(.command) }
      if flags.contains(.option) { modifiers.insert(.option) }
      if flags.contains(.control) { modifiers.insert(.control) }
      if ComposerInputPolicy.sendsReturn(
        policy: sendKey, modifiers: modifiers,
        markedText: hasMarkedText(), canSubmit: canSubmit)
      {
        submit()
        return
      }
    }
    super.keyDown(with: event)
  }
}
private final class ChatInputScrollView: NSScrollView {
  override func tile() {
    super.tile()
    guard let editor = documentView as? NSTextView else { return }
    editor.minSize = NSSize(width: 0, height: contentSize.height)
    let size = NSSize(
      width: contentSize.width, height: max(editor.frame.height, contentSize.height))
    if editor.frame.size != size { editor.setFrameSize(size) }
  }
}
struct ComposerTextView: NSViewRepresentable {
  @EnvironmentObject private var store: WorkspaceStore
  @Binding var text: String
  let sendKey: ChatSendKey
  let textSize: Double
  let enabled: Bool
  let canSubmit: Bool
  let submit: () -> Void
  var pastePNG: (Data) -> Void = { _ in }
  var unsupportedImage: () -> Void = {}
  var dropFiles: ([NSItemProvider]) -> Bool = { _ in false }
  final class Coordinator: NSObject, NSTextViewDelegate {
    struct Owner: Equatable {
      let epoch: Int64
      let chat: String?
      let generation: UUID

      @MainActor init(_ store: WorkspaceStore) {
        epoch = store.identityEpoch
        chat = store.selected
        // 会话切换时同步更新，能识别在同一次视图刷新前切走又切回的情况。
        generation = store.fileDropGeneration
      }
    }
    var parent: ComposerTextView
    var owner: Owner?
    let history = UndoManager()
    init(_ parent: ComposerTextView) { self.parent = parent }
    func undoManager(for view: NSTextView) -> UndoManager? { history }
    @MainActor func accepts(_ source: Owner) -> Bool {
      parent.enabled && source == owner && source == Owner(parent.store)
    }
    func textDidChange(_ notification: Notification) {
      guard let owner, accepts(owner), let editor = notification.object as? NSTextView else { return }
      editor.needsDisplay = true
      parent.text = editor.string
    }
  }
  func makeCoordinator() -> Coordinator { Coordinator(self) }
  func makeNSView(context: Context) -> NSScrollView {
    let scroll = ChatInputScrollView()
    let editor = ChatInputTextView(frame: .zero)
    scroll.drawsBackground = false
    scroll.hasVerticalScroller = true
    scroll.autohidesScrollers = true
    scroll.borderType = .noBorder
    editor.isRichText = false
    editor.importsGraphics = false
    editor.drawsBackground = false
    editor.isVerticallyResizable = true
    editor.isHorizontallyResizable = false
    editor.autoresizingMask = [.width]
    editor.minSize = .zero
    editor.maxSize = NSSize(
      width: CGFloat.greatestFiniteMagnitude, height: CGFloat.greatestFiniteMagnitude)
    editor.textContainer?.widthTracksTextView = true
    editor.textContainer?.containerSize = NSSize(width: 0, height: CGFloat.greatestFiniteMagnitude)
    editor.textContainerInset = NSSize(width: 2, height: 4)
    editor.isAutomaticQuoteSubstitutionEnabled = false
    editor.isAutomaticDashSubstitutionEnabled = false
    editor.isAutomaticTextReplacementEnabled = false
    editor.isAutomaticSpellingCorrectionEnabled = false
    editor.allowsUndo = true
    editor.delegate = context.coordinator
    editor.setAccessibilityIdentifier("chat.input")
    scroll.documentView = editor
    update(editor, context: context)
    return scroll
  }
  func sizeThatFits(_ proposal: ProposedViewSize, nsView: NSScrollView, context: Context) -> CGSize? {
    guard let width = proposal.width, width.isFinite, width > 0,
          let editor = nsView.documentView as? NSTextView, let font = editor.font else { return nil }
    let inset = editor.textContainerInset
    let padding = editor.textContainer?.lineFragmentPadding ?? 0
    let lineHeight = ceil(font.ascender - font.descender + font.leading)
    let maxHeight = 6 * lineHeight
    let available = max(1, width - 2 * (inset.width + padding))
    // Include the insertion line after a trailing newline.
    let draft = text.isEmpty || text.hasSuffix("\n") ? text + " " : text
    let measured = (draft as NSString).boundingRect(
      with: NSSize(width: available, height: maxHeight),
      options: [.usesLineFragmentOrigin, .usesFontLeading], attributes: [.font: font])
    return CGSize(width: width, height: 2 * inset.height + min(maxHeight, max(2 * lineHeight, ceil(measured.height))))
  }

  func updateNSView(_ scroll: NSScrollView, context: Context) {
    guard let editor = scroll.documentView as? ChatInputTextView else { return }
    update(editor, context: context)
  }
  static func dismantleNSView(_ scroll: NSScrollView, coordinator: Coordinator) {
    coordinator.owner = nil
    (scroll.documentView as? NSTextView)?.delegate = nil
    coordinator.history.removeAllActions()
  }
  private func update(_ editor: ChatInputTextView, context: Context) {
    // 切换语言只重绘占位文案，不替换编辑器或中断当前输入法组合。
    _ = context.environment.locale
    editor.placeholder = appText("composer_text.input_message_2156709a7")
    editor.setAccessibilityLabel(appText("composer_text.input_message_a41045264"))
    let coordinator = context.coordinator
    let owner = Coordinator.Owner(store)
    let changed = coordinator.owner != owner
    if changed {
      // Binding 始终指向当前草稿。先隔离旧会话输入法回调，再装入新草稿。
      editor.delegate = nil
      if editor.hasMarkedText() {
        editor.inputContext?.discardMarkedText()
        editor.unmarkText()
      }
    }
    coordinator.parent = self
    coordinator.owner = owner
    editor.sendKey = sendKey
    editor.canSubmit = enabled && canSubmit
    editor.submit = { [weak coordinator] in
      guard let coordinator, coordinator.accepts(owner), coordinator.parent.canSubmit else { return }
      coordinator.parent.submit()
    }
    editor.pastePNG = { [weak coordinator] data in
      guard let coordinator, coordinator.accepts(owner) else { return }
      coordinator.parent.pastePNG(data)
    }
    editor.unsupportedImage = { [weak coordinator] in
      guard let coordinator, coordinator.accepts(owner) else { return }
      coordinator.parent.unsupportedImage()
    }
    editor.dropFiles = { [weak coordinator] files in
      guard let coordinator, coordinator.accepts(owner) else { return false }
      return coordinator.parent.dropFiles(files)
    }
    let hint = sendKey.hint + appText("composer_text.drag_input_box_b9d091a24")
    editor.toolTip = hint
    editor.setAccessibilityHelp(hint)
    editor.isEditable = enabled
    editor.isSelectable = true
    editor.font = .systemFont(ofSize: textSize)
    editor.textColor = .labelColor
    if changed || (editor.string != text && !editor.hasMarkedText()) {
      let selection = editor.selectedRange()
      editor.string = text
      editor.needsDisplay = true
      let length = (text as NSString).length
      let location = changed ? length : min(selection.location, length)
      editor.setSelectedRange(
        NSRange(location: location, length: min(selection.length, length - location)))
      coordinator.history.removeAllActions()
    }
    if changed { editor.delegate = coordinator }
  }
}
