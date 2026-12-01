import AppKit
import QuartzCore

// AppKit can synthesize a default Return action when showing a sheet even if
// defaultButtonCell was cleared. Approval requires an explicit button action.
@MainActor private final class ApprovalWindow:NSPanel {
  override func sendEvent(_ event:NSEvent) {
    if event.type == .keyDown && (event.keyCode == 36 || event.keyCode == 76),
       (firstResponder as? NSTextView)?.isEditable != true { return }
    super.sendEvent(event)
  }
}

// A native per-call approval window. Closing or aborting never grants permission.
@MainActor final class ToolApprovalPanel: NSObject, NSWindowDelegate {
  let window:NSPanel = ApprovalWindow(contentRect:NSRect(x:0,y:0,width:590,height:600),styleMask:[.titled,.closable],backing:.buffered,defer:false)
  var messageText = ""
  var informativeText = ""
  var accessoryView:NSView?
  var validateResponse: ((NSApplication.ModalResponse) -> Bool)?
  var closeResponse:NSApplication.ModalResponse = .alertSecondButtonReturn
  private(set) var buttons:[NSButton] = []
  private var completion:((NSApplication.ModalResponse)->Void)?
  override init() { super.init(); window.delegate=self; window.isReleasedWhenClosed=false; window.title="操作授权" }
  func addButton(withTitle title:String) {
    let button=NSButton(title:title,target:self,action:#selector(decide(_:)))
    button.tag=buttons.count;button.bezelStyle = .rounded;button.keyEquivalent=buttons.count == 1 ? "\u{1b}" : ""
    buttons.append(button)
  }
  @objc private func decide(_ sender:NSButton) {
    let responses:[NSApplication.ModalResponse] = [.alertFirstButtonReturn, .alertSecondButtonReturn, .alertThirdButtonReturn]
    guard responses.indices.contains(sender.tag) else { return }
    let response = responses[sender.tag]
    if validateResponse?(response) != false { finish(response) }
  }
  func windowShouldClose(_ sender:NSWindow)->Bool {
    finish(closeResponse);return false
  }
  func cancel() { finish(.abort) }
  private func finish(_ result:NSApplication.ModalResponse) {
    guard let callback=completion else {return}
    completion=nil
    if let parent=window.sheetParent {parent.endSheet(window,returnCode:result)}
    window.orderOut(nil)
    callback(result)
  }
  func present(for parent:NSWindow?, completion:@escaping (NSApplication.ModalResponse)->Void) {
    precondition(self.completion == nil)
    self.completion=completion
    let body=NSStackView();body.orientation = .vertical;body.alignment = .leading;body.spacing=14
    let title=NSTextField(wrappingLabelWithString:messageText);title.font = .boldSystemFont(ofSize:17)
    let description=NSTextField(wrappingLabelWithString:informativeText);description.preferredMaxLayoutWidth=540
    body.addArrangedSubview(title);body.addArrangedSubview(description)
    if let accessoryView {body.addArrangedSubview(accessoryView)}
    let actions=NSStackView();actions.spacing=12
    for button in buttons.reversed(){actions.addArrangedSubview(button)}
    body.addArrangedSubview(actions)
    let content=NSView(frame:NSRect(x:0,y:0,width:590,height:600));window.contentView=content
    content.addSubview(body);body.translatesAutoresizingMaskIntoConstraints=false
    NSLayoutConstraint.activate([body.leadingAnchor.constraint(equalTo:content.leadingAnchor,constant:24),body.trailingAnchor.constraint(equalTo:content.trailingAnchor,constant:-24),body.topAnchor.constraint(equalTo:content.topAnchor,constant:24),body.bottomAnchor.constraint(equalTo:content.bottomAnchor,constant:-24)])
    window.defaultButtonCell=nil
    if let parent {parent.beginSheet(window) { [weak self] result in self?.finish(result) }}
    else {window.center();window.makeKeyAndOrderFront(nil)}
    window.orderFrontRegardless()
    NSApplication.shared.activate()
    content.layoutSubtreeIfNeeded()
    content.needsDisplay=true
    window.display()
    CATransaction.flush()
  }
}
