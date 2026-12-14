import AppKit
import SwiftUI

// NSTextInputClient remains responsible for marked text and candidate selection.
// Return is intercepted before interpretation only when no IME composition exists.
private final class ChatInputTextView: NSTextView {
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
    ("输入消息…" as NSString).draw(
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
    var parent: ComposerTextView
    init(_ parent: ComposerTextView) { self.parent = parent }
    func textDidChange(_ notification: Notification) {
      guard let editor = notification.object as? NSTextView else { return }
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
    editor.setAccessibilityLabel("输入消息")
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
  private func update(_ editor: ChatInputTextView, context: Context) {
    context.coordinator.parent = self
    editor.sendKey = sendKey
    editor.canSubmit = enabled && canSubmit
    editor.submit = submit
    editor.pastePNG = pastePNG
    editor.unsupportedImage = unsupportedImage
    editor.dropFiles = dropFiles
    editor.isEditable = enabled
    editor.isSelectable = true
    editor.font = .systemFont(ofSize: textSize)
    editor.textColor = .labelColor
    if editor.string != text && !editor.hasMarkedText() {
      let selection = editor.selectedRange()
      editor.string = text
      editor.needsDisplay = true
      let length = (text as NSString).length
      let location = min(selection.location, length)
      editor.setSelectedRange(
        NSRange(location: location, length: min(selection.length, length - location)))
      editor.undoManager?.removeAllActions()
    }
  }
}
