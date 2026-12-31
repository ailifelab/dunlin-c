import AppKit
import QuartzCore
import CDesktop

struct TurnToolClass: Hashable {
  let tool: String
  let executable: String
  let target: String
  let explanation: String
  private struct SSH: Decodable {
    let host: String
    let user: String
    let port: Int
    let identity: String
    let knownHosts: String
  }
  private struct LocalCommand: Decodable {
    let executable: String
    let target: String
    let readonly: Bool
  }
  static func classify(_ tool: String, _ arguments: String, workspace: String) -> TurnToolClass? {
    if ["docker_compose_up", "docker_compose_down"].contains(tool), workspace.hasPrefix("/") {
      return TurnToolClass(tool: tool, executable: "dunlin-docker-broker", target: workspace,
        explanation: appText("tool_approval_panel.docker_projects_bind_workspace_d26e7ad84", "\(tool)"))
    }
    if let raw = dc_ssh_class_target(tool, arguments) {
      defer { dc_free(raw) }
      let target = String(cString: raw)
      guard let ssh = try? JSONDecoder().decode(SSH.self, from: Data(target.utf8)) else { return nil }
      let host = (ssh.user.isEmpty ? "" : ssh.user + "@") + ssh.host + ":" + String(ssh.port)
      return TurnToolClass(tool: tool, executable: "/usr/bin/ssh", target: target,
        explanation: appText("tool_approval_panel.do_ask_any_more_4ce27a8ad", "\(host)"))
    }
    if ["shell", "exec"].contains(tool) {
      guard let raw = dc_local_command_class_target(tool, arguments, workspace, NSHomeDirectory()) else { return nil }
      defer { dc_free(raw) }
      guard let command = try? JSONDecoder().decode(LocalCommand.self,
        from: Data(String(cString: raw).utf8)) else { return nil }
      return TurnToolClass(tool: tool, executable: command.executable, target: command.target,
        explanation: command.readonly
          ? appText("tool_approval_panel.do_ask_any_more_49bbde751", "\(command.executable)")
          : appText("tool_approval_panel.only_identical_commands_d4d081d62"))
    }
    let fileKey: String
    switch tool {
    case "write_file", "patch_file", "mkdir_workspace": fileKey = "path"
    case "write", "edit": fileKey = "file_path"
    default: return nil
    }
    guard workspace.hasPrefix("/"), workspace.rangeOfCharacter(from: .controlCharacters) == nil,
      let args = try? JSONSerialization.jsonObject(with: Data(arguments.utf8)) as? [String: Any],
      let path = args[fileKey] as? String, path.rangeOfCharacter(from: .controlCharacters) == nil,
      !path.contains("\\") else { return nil }
    // 只为宿主已核验的 workspace-write 生成范围键。按 C 端绑定根逐字节匹配，避免 URL 归一化吞掉越界分量。
    let root = workspace.hasSuffix("/") ? String(workspace.dropLast()) : workspace
    let prefix = root + "/"
    let slash = UInt8(ascii: "/")
    let absolute = path.utf8.first == slash
    guard !root.isEmpty, !absolute || path.utf8.starts(with: prefix.utf8) else { return nil }
    let relative = path.utf8.dropFirst(absolute ? prefix.utf8.count : 0)
    let parts = relative.split(separator: slash, omittingEmptySubsequences: false)
    guard parts.allSatisfy({ !$0.isEmpty && !$0.elementsEqual(".".utf8) && !$0.elementsEqual("..".utf8) }) else { return nil }
    let parent = relative.lastIndex(of: slash).map { prefix + String(decoding: relative[..<$0], as: UTF8.self) } ?? root
    return TurnToolClass(tool: tool, executable: "workspace-file", target: parent,
      explanation: appText("tool_approval_panel.do_ask_any_more_d4a2cd3fc", "\(parent)", "\(tool)"))
  }
}

// One object per Callbacks/ChatRun. No persistence, no captured Store or task.
// Cancellation may invalidate from a worker; every access uses this lock.
final class TurnClassAuthorizations: @unchecked Sendable {
  private let lock = NSLock()
  private var active = true
  private struct Key: Hashable {
    let kind: TurnToolClass
    let risk: String
  }
  private var rules: [Key: ToolApprovalAudit] = [:]
  func source(for kind: TurnToolClass, risk: String) -> ToolApprovalAudit? {
    lock.lock(); defer { lock.unlock() }
    guard active, let source = rules[Key(kind: kind, risk: risk)] else { return nil }
    return ToolApprovalAudit(via: "turn_class", firstApprovedAt: source.firstApprovedAt, approvedBy: source.approvedBy)
  }
  func remember(_ source: ToolApprovalAudit, for kind: TurnToolClass, risk: String) -> Bool {
    lock.lock(); defer { lock.unlock() }
    guard active else { return false }
    rules[Key(kind: kind, risk: risk)] = source
    return true
  }
  func invalidate() {
    lock.lock(); active = false; rules.removeAll(); lock.unlock()
  }
}

// AppKit can synthesize a default Return action when showing a sheet even if
// defaultButtonCell was cleared. Approval requires an explicit button action.
@MainActor private final class ApprovalWindow:NSPanel {
  override func sendEvent(_ event:NSEvent) {
    if event.type == .keyDown && (event.keyCode == 36 || event.keyCode == 76),
       (firstResponder as? NSTextView)?.isEditable != true { return }
    super.sendEvent(event)
  }
}

@MainActor private final class ApprovalDocumentView:NSView {
  override var isFlipped:Bool { true }
}

// Scroll the explanation, not the decision buttons. Long paths and task
// descriptions may need more room than the current screen can provide.
@MainActor private final class ApprovalContentView:NSView {
  private let scroll=NSScrollView()
  private let document=ApprovalDocumentView()
  private let title:NSTextField
  private let explanation:NSTextField
  private let accessory:NSView?
  private let actions=NSStackView()

  init(title:String, explanation:String, accessory:NSView?, buttons:[NSButton]) {
    self.title=NSTextField(wrappingLabelWithString:title)
    self.explanation=NSTextField(wrappingLabelWithString:explanation)
    self.accessory=accessory
    super.init(frame:NSRect(x:0,y:0,width:700,height:640))
    self.title.font = .boldSystemFont(ofSize:19)
    self.explanation.font = .systemFont(ofSize:14)
    self.explanation.isSelectable=true
    document.addSubview(self.title);document.addSubview(self.explanation)
    if let accessory {document.addSubview(accessory)}
    scroll.documentView=document
    scroll.hasVerticalScroller=true
    scroll.drawsBackground=false
    scroll.setAccessibilityIdentifier("approval.content.scroll")
    addSubview(scroll)
    actions.spacing=12
    for button in buttons.reversed() {
      button.font = .systemFont(ofSize:14)
      button.heightAnchor.constraint(greaterThanOrEqualToConstant:34).isActive=true
      actions.addArrangedSubview(button)
    }
    let fit = actions.fittingSize
    actions.frame = NSRect(x: 0, y: 0, width: max(120, fit.width), height: max(44, fit.height))
    addSubview(actions)
  }
  required init?(coder:NSCoder) {nil}

  private func height(_ label:NSTextField, width:CGFloat)->CGFloat {
    label.preferredMaxLayoutWidth=width
    let measured=(label.stringValue as NSString).boundingRect(
      with:NSSize(width:width,height:.greatestFiniteMagnitude),
      options:[.usesLineFragmentOrigin,.usesFontLeading],
      attributes:[.font:label.font ?? NSFont.systemFont(ofSize:14)])
    return max(24,ceil(measured.height)+4)
  }
  override func layout() {
    super.layout()
    let inset:CGFloat=24,width=max(1,bounds.width-2*inset)
    let actionSize=actions.fittingSize
    let actionHeight=max(34,actionSize.height)
    actions.frame=NSRect(x:bounds.width-inset-min(width,actionSize.width),y:inset,
      width:min(width,actionSize.width),height:actionHeight)
    scroll.frame=NSRect(x:inset,y:inset+actionHeight+16,width:width,
      height:max(1,bounds.height-2*inset-actionHeight-16))
    let available=max(1,scroll.contentSize.width)
    let titleHeight=height(title,width:available)
    let explanationHeight=height(explanation,width:available)
    title.frame=NSRect(x:0,y:0,width:available,height:titleHeight)
    explanation.frame=NSRect(x:0,y:titleHeight+12,width:available,height:explanationHeight)
    var end=titleHeight+12+explanationHeight
    if let accessory {
      accessory.setFrameSize(NSSize(width:available,height:accessory.frame.height))
      accessory.layoutSubtreeIfNeeded()
      let size=max(accessory.frame.height,accessory.fittingSize.height)
      accessory.frame=NSRect(x:0,y:end+18,width:available,height:size)
      end+=18+size
    }
    document.setFrameSize(NSSize(width:available,height:end+8))
  }
}

// A native per-call approval window. Closing or aborting never grants permission.
@MainActor final class ToolApprovalPanel: NSObject, NSWindowDelegate {
  // 每次请求单独标识，旧的查看按钮不能唤起同一回合的下一次审批。
  let presentationID = UUID()
  let window:NSPanel = ApprovalWindow(contentRect:NSRect(x:0,y:0,width:700,height:640),styleMask:[.titled,.closable,.resizable],backing:.buffered,defer:false)
  var messageText = ""
  var informativeText = ""
  var accessoryView:NSView?
  var validateResponse: ((NSApplication.ModalResponse) -> Bool)?
  var closeResponse:NSApplication.ModalResponse = .alertSecondButtonReturn
  private(set) var buttons:[NSButton] = []
  private var completion:((NSApplication.ModalResponse)->Void)?
  override init() {
    super.init();window.delegate=self;window.isReleasedWhenClosed=false;window.title=appText("tool_approval_panel.operation_authorization_f64991913")
    window.minSize=NSSize(width:640,height:420)
    window.level = .modalPanel
    window.hidesOnDeactivate=true
  }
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
  func showPendingRequest() {
    guard completion != nil else { return }
    // 面板在应用退到后台时隐藏。用户主动找回请求时先激活应用，再把对应窗口带到前面，
    // 不对其他应用强制前置，也不在焦点变化时自行重试。
    NSApplication.shared.activate()
    if let parent = window.sheetParent { parent.makeKeyAndOrderFront(nil) }
    window.makeKeyAndOrderFront(nil)
  }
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
    prepareContent()
    // 仅首次展示和用户主动查看时前置，避免多个待审批窗口在切换应用或窗口时争抢焦点。
    if let parent {parent.beginSheet(window) { [weak self] result in self?.finish(result) }}
    else {window.center();window.makeKeyAndOrderFront(nil)}
    window.orderFrontRegardless()
    NSApplication.shared.activate()
    window.contentView?.layoutSubtreeIfNeeded()
    window.contentView?.needsDisplay=true
    window.display()
    CATransaction.flush()
  }
  // Construct without ordering the window, also used by native layout checks.
  func prepareContent() {
    window.contentView=ApprovalContentView(title:messageText,explanation:informativeText,
      accessory:accessoryView,buttons:buttons)
    window.defaultButtonCell=nil
  }
}
