import AppKit

/// A display-only projection. Original arguments remain with the approval owner;
/// this view retains only redacted text and never supplies execution arguments.
@MainActor final class ApprovalArgumentsView: NSView {
  private struct Row {
    var text: String
    var color: NSColor? = nil
  }
  private struct Content {
    var header: [Row]
    var lines: [Row] = []
    var footer: [Row] = []
    var collapsible = false
  }
  private let content: Content
  private let scroll = NSScrollView()
  private let text = NSTextView()
  private let more = NSButton()
  private var expanded = false

  init(tool: String, arguments: String, width: CGFloat, height: CGFloat = 220) {
    content = Self.project(tool: tool, arguments: arguments)
    super.init(frame: NSRect(x: 0, y: 0, width: width, height: height))
    text.isEditable = false
    text.isSelectable = true
    text.isVerticallyResizable = true
    text.isHorizontallyResizable = false
    text.autoresizingMask = [.width]
    text.textContainerInset = NSSize(width: 8, height: 8)
    text.textContainer?.widthTracksTextView = true
    text.setAccessibilityIdentifier("approval.arguments.text")
    scroll.documentView = text
    scroll.hasVerticalScroller = true
    scroll.borderType = .bezelBorder
    addSubview(scroll)
    more.target = self
    more.action = #selector(togglePreview)
    more.bezelStyle = .rounded
    more.setAccessibilityIdentifier("approval.arguments.expand")
    more.isHidden = !content.collapsible
    addSubview(more)
    render()
  }

  required init?(coder: NSCoder) { nil }

  override func layout() {
    super.layout()
    let controls: CGFloat = content.collapsible ? 30 : 0
    scroll.frame = NSRect(x: 0, y: controls, width: bounds.width, height: max(1, bounds.height - controls))
    more.frame = NSRect(x: 0, y: 0, width: bounds.width, height: 26)
    text.textContainer?.containerSize = NSSize(width: max(1, scroll.contentSize.width - 16), height: .greatestFiniteMagnitude)
    if let container = text.textContainer, let manager = text.layoutManager {
      manager.ensureLayout(for: container)
      text.setFrameSize(NSSize(width: max(1, scroll.contentSize.width),
                              height: max(scroll.contentSize.height, manager.usedRect(for: container).height + 16)))
    }
  }

  @objc private func togglePreview() {
    expanded.toggle()
    render()
    scroll.contentView.scroll(to: .zero)
    scroll.reflectScrolledClipView(scroll.contentView)
  }

  private func render() {
    let visible = content.collapsible && !expanded ? Array(content.lines.prefix(20)) : content.lines
    let result = NSMutableAttributedString()
    for row in content.header + visible + content.footer {
      var attributes: [NSAttributedString.Key: Any] = [
        .font: NSFont.monospacedSystemFont(ofSize: 14, weight: .regular),
        .foregroundColor: NSColor.labelColor
      ]
      if let color = row.color { attributes[.backgroundColor] = color }
      result.append(NSAttributedString(string: row.text + "\n", attributes: attributes))
    }
    text.textStorage?.setAttributedString(result)
    more.title = expanded ? "收起到前 20 行" : "展开其余 \(content.lines.count - 20) 行"
    needsLayout = true
    layoutSubtreeIfNeeded()
  }

  private static let sensitive: Set<String> = [
    "apikey", "token", "secret", "accesstoken", "refreshtoken", "clientsecret", "password", "authorization"
  ]
  private static func isSensitive(_ key: String) -> Bool {
    sensitive.contains(key.lowercased().filter { $0.isLetter || $0.isNumber })
  }
  private static func secrets(in value: Any) -> [String] {
    if let object = value as? [String: Any] {
      return object.flatMap { key, value in
        if isSensitive(key), let value = value as? String, !value.isEmpty { return [value] }
        return secrets(in: value)
      }
    }
    if let array = value as? [Any] { return array.flatMap { secrets(in: $0) } }
    return []
  }
  private static func redact(_ string: String, known: [String]) -> String {
    var result = string
    for secret in known.sorted(by: { $0.count > $1.count }) {
      result = result.replacingOccurrences(of: secret, with: "******")
    }
    let key = #"(?:api[_-]?key|(?:access[_-]?|refresh[_-]?)?token|(?:client[_-]?)?secret|password|authorization)"#
    let value = #"(?:"(?:\\.|[^"\\])*(?:"|$)|'(?:\\.|[^'\\])*(?:'|$)|(?:\\.|[^\s,;}\]"'])+)"#
    // An unquoted Authorization header is a multiword value (Bearer/Basic,
    // Digest, etc.). Hide the remaining header line, not only the scheme.
    // One pass preserves shell quote boundaries without trusting a mask that
    // might itself have been present in the untrusted input.
    let authorization = #"(?i)(?:('authorization[ \t]*[:=][ \t]*)[^'\r\n]*(')|("authorization[ \t]*[:=][ \t]*)[^"\r\n]*(")|((?:["']?authorization["']?[ \t]*[:=][ \t]*|--authorization(?:=|[ \t]+)))(?:"(?:\\.|[^"\\])*(?:"|$)|'(?:\\.|[^'\\])*(?:'|$)|[^\r\n]+))"#
    if let regex = try? NSRegularExpression(pattern: authorization) {
      let source = result as NSString
      let masked = NSMutableString(string: result)
      for match in regex.matches(in: result, range: NSRange(location: 0, length: source.length)).reversed() {
        let group = match.range(at: 1).location != NSNotFound ? 1 : match.range(at: 3).location != NSNotFound ? 3 : 5
        let prefix = source.substring(with: match.range(at: group))
        let close = group == 5 ? "" : source.substring(with: match.range(at: group + 1))
        masked.replaceCharacters(in: match.range, with: prefix + "******" + close)
      }
      result = masked as String
    }
    for prefix in [#"(["']?"# + key + #"["']?\s*[:=]\s*)"#, #"(--"# + key + #"(?:=|\s+))"#] {
      if let regex = try? NSRegularExpression(pattern: "(?i)" + prefix + value) {
        result = regex.stringByReplacingMatches(in: result, range: NSRange(result.startIndex..., in: result),
                                                withTemplate: "$1******")
      }
    }
    return result
  }
  private static func sanitized(_ value: Any, known: [String]) -> Any {
    if let object = value as? [String: Any] {
      var result: [String: Any] = [:]
      for key in object.keys.sorted() {
        let displayKey = redact(key, known: known)
        var uniqueKey = displayKey
        var suffix = 2
        while result[uniqueKey] != nil {
          uniqueKey = "\(displayKey) [\(suffix)]"
          suffix += 1
        }
        result[uniqueKey] = isSensitive(key) ? "******" : sanitized(object[key]!, known: known)
      }
      return result
    }
    if let array = value as? [Any] { return array.map { sanitized($0, known: known) } }
    if let string = value as? String { return redact(string, known: known) }
    return value
  }
  private static func pretty(_ value: Any) -> String {
    guard let data = try? JSONSerialization.data(withJSONObject: value,
            options: [.prettyPrinted, .sortedKeys, .withoutEscapingSlashes, .fragmentsAllowed]) else {
      return "参数无法呈现，已隐藏原始内容。"
    }
    return String(decoding: data, as: UTF8.self)
  }
  private static func lines(_ string: String) -> [String] {
    guard !string.isEmpty else { return [] }
    var result = string.replacingOccurrences(of: "\r\n", with: "\n")
      .replacingOccurrences(of: "\r", with: "\n").components(separatedBy: "\n")
    if result.last == "" { result.removeLast() }
    return result
  }
  private static func quoted(_ argument: String) -> String {
    let literal = CharacterSet(charactersIn: "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_./:=+-")
    if !argument.isEmpty && argument.unicodeScalars.allSatisfy({ literal.contains($0) }) { return argument }
    return "'" + argument.replacingOccurrences(of: "'", with: "'\"'\"'") + "'"
  }
  private static func project(tool: String, arguments: String) -> Content {
    guard let original = try? JSONSerialization.jsonObject(with: Data(arguments.utf8), options: [.fragmentsAllowed]) else {
      return Content(header: [Row(text: "参数不是有效 JSON，已隐藏原始内容。")])
    }
    var known = secrets(in: original)
    // argv already defines value boundaries. A single --token=value argument
    // may contain spaces; do not rediscover those boundaries from joined text.
    if tool == "exec", let fields = original as? [String: Any], let argv = fields["argv"] as? [String] {
      var secretNext = false
      for arg in argv {
        if secretNext { if !arg.isEmpty { known.append(arg) }; secretNext = false; continue }
        if arg.hasPrefix("--") {
          let parts = arg.dropFirst(2).split(separator: "=", maxSplits: 1, omittingEmptySubsequences: false)
          if let name = parts.first, isSensitive(String(name)) {
            if parts.count == 2 { if !parts[1].isEmpty { known.append(String(parts[1])) } }
            else { secretNext = true }
          }
        }
      }
    }
    let safe = sanitized(original, known: known)
    guard let fields = safe as? [String: Any] else { return Content(header: [Row(text: pretty(safe))]) }
    func string(_ keys: String...) -> String? {
      for key in keys { if let value = fields[key] as? String { return value } }
      return nil
    }
    func version() -> [Row] {
      guard let hash = string("expected_sha256") else { return [] }
      return [Row(text: hash == "new" ? "版本：新文件" : "版本：\(hash.prefix(8))…")]
    }
    func extras(excluding names: [String]) -> [Row] {
      let extra = fields.filter { !names.contains($0.key) }
      return extra.isEmpty ? [] : [Row(text: "其他参数："), Row(text: pretty(extra))]
    }
    let path = string("path", "file_path")?.replacingOccurrences(of: "\n", with: "⏎")
      .replacingOccurrences(of: "\r", with: "⏎")
    if ["patch_file", "edit"].contains(tool), let path,
       let old = string("old_text", "old_string"), let new = string("new_text", "new_string") {
      return Content(header: [Row(text: "文件：\(path)")] + version(),
        lines: lines(old).map { Row(text: "-" + $0, color: .systemRed.withAlphaComponent(0.14)) }
          + lines(new).map { Row(text: "+" + $0, color: .systemGreen.withAlphaComponent(0.14)) },
        footer: extras(excluding: ["path", "file_path", "old_text", "new_text", "old_string", "new_string", "expected_sha256"]))
    }
    if ["write_file", "write"].contains(tool), let path, let content = string("text", "content") {
      let originalFields = original as? [String: Any]
      let bytes = ((originalFields?["text"] ?? originalFields?["content"]) as? String)?.utf8.count ?? 0
      let preview = lines(content).map { Row(text: $0) }
      return Content(header: [Row(text: "文件：\(path)"), Row(text: "\(bytes) 字节 · \(preview.count) 行")] + version(),
        lines: preview, footer: extras(excluding: ["path", "file_path", "text", "content", "expected_sha256"]),
        collapsible: preview.count > 20)
    }
    if tool == "shell", let command = string("command") {
      return Content(header: [Row(text: command)], footer: extras(excluding: ["command"]))
    }
    if tool == "exec" {
      if let executable = string("executable"), let argv = fields["argv"] as? [String] {
        let command = ([executable] + argv).map(quoted).joined(separator: " ")
        return Content(header: [Row(text: command)], footer: extras(excluding: ["executable", "argv"]))
      }
      if let command = string("command") { return Content(header: [Row(text: command)], footer: extras(excluding: ["command"])) }
    }
    return Content(header: [Row(text: pretty(safe))])
  }
}
