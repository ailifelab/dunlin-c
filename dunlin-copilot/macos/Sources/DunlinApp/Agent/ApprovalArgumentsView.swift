import AppKit

/// A display-only projection. Original arguments remain with the approval owner;
/// this view retains only redacted text and never supplies execution arguments.
@MainActor final class ApprovalArgumentsView: NSView {
  private struct CommandReview: Decodable {
    struct Item: Decodable {
      let line, start, end: Int
      let reason: String
    }
    let total: Int
    let items: [Item]
  }
  private struct Row {
    var text: String
    var color: NSColor? = nil
  }
  private struct Content {
    var header: [Row]
    var lines: [Row] = []
    var footer: [Row] = []
    var collapsible = false
    var commandContext = false
  }
  private let content: Content
  private let scroll = NSScrollView()
  private let text = NSTextView()
  private let more = NSButton()
  private var expanded = false

  init(tool: String, arguments: String, width: CGFloat, height: CGFloat = 220, review: String? = nil) {
    content = Self.project(tool: tool, arguments: arguments, review: review)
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
    let visible = content.collapsible && !expanded ? Array(content.lines.prefix(content.commandContext ? 0 : 20)) : content.lines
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
    more.title = expanded ? appText("approval_arguments.before_closing_rows_6b2f782ee") : appText("approval_arguments.expand_remaining_rows_4865576b7", "\(content.lines.count - 20)")
    if content.commandContext { more.title = expanded ? appText("approval_arguments.put_full_order_away_649ca7d69") : appText("approval_arguments.view_full_command_7f28c0182") }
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
      return appText("approval_arguments.arguments_presented_3b551dc57")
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
  private static func project(tool: String, arguments: String, review: String?) -> Content {
    guard let original = try? JSONSerialization.jsonObject(with: Data(arguments.utf8), options: [.fragmentsAllowed]) else {
      return Content(header: [Row(text: appText("approval_arguments.parameters_valid_json_e1c0e7d0a"))])
    }
    var known = secrets(in: original)
    // argv already defines value boundaries. A single --token=value argument
    // may contain spaces; do not rediscover those boundaries from joined text.
    if ["exec", "host_exec"].contains(tool), let fields = original as? [String: Any], let argv = fields["argv"] as? [String] {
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
      return [Row(text: hash == "new" ? appText("approval_arguments.version_new_document_fa5d36476") : appText("approval_arguments.version_8ef4e358a", "\(hash.prefix(8))"))]
    }
    func extras(excluding names: [String]) -> [Row] {
      if tool == "ssh_exec", let target = string("target"), !names.contains("target") {
        var rows = [Row(text: appText("approval_arguments.remote_host_aa4b0b5e3") + target)]
        if let timeout = fields["timeout_ms"] as? NSNumber { rows.append(Row(text: appText("approval_arguments.timeout_ms_4784bb37e", "\(timeout)"))) }
        return rows + extras(excluding: names + ["target","timeout_ms"])
      }
      let extra = fields.filter { !names.contains($0.key) }
      return extra.isEmpty ? [] : [Row(text: appText("approval_arguments.other_parameters_7633ee2f8")), Row(text: pretty(extra))]
    }
    let path = string("path", "file_path")?.replacingOccurrences(of: "\n", with: "⏎")
      .replacingOccurrences(of: "\r", with: "⏎")
    if ["patch_file", "edit"].contains(tool), let path,
       let old = string("old_text", "old_string"), let new = string("new_text", "new_string") {
      return Content(header: [Row(text: appText("approval_arguments.documents_a3ea22b57", "\(path)"))] + version(),
        lines: lines(old).map { Row(text: "-" + $0, color: .systemRed.withAlphaComponent(0.14)) }
          + lines(new).map { Row(text: "+" + $0, color: .systemGreen.withAlphaComponent(0.14)) },
        footer: extras(excluding: ["path", "file_path", "old_text", "new_text", "old_string", "new_string", "expected_sha256"]))
    }
    if ["write_file", "write"].contains(tool), let path, let content = string("text", "content") {
      let originalFields = original as? [String: Any]
      let bytes = ((originalFields?["text"] ?? originalFields?["content"]) as? String)?.utf8.count ?? 0
      let preview = lines(content).map { Row(text: $0) }
      return Content(header: [Row(text: appText("approval_arguments.documents_a3ea22b57", "\(path)")), Row(text: appText("approval_arguments.bytes_lines_b8ef88d3f", "\(bytes)", "\(preview.count)"))] + version(),
        lines: preview, footer: extras(excluding: ["path", "file_path", "text", "content", "expected_sha256"]),
        collapsible: preview.count > 20)
    }
    // Only the synchronous host callback supplies this projection. Tool
    // arguments cannot choose their own risk labels or visible ranges.
    if let review, let data = try? JSONDecoder().decode(CommandReview.self, from: Data(review.utf8)),
       let raw = (original as? [String: Any])?["command"] as? String,
       let command = string("command"), data.total > 1, !data.items.isEmpty, data.items.count <= data.total {
      let bytes = Array(raw.utf8)
      var rows = [Row(text: appText("approval_arguments.recognition_required_automatic_2a4152a49", "\(data.items.count)", "\(data.total - data.items.count)"))]
      var end = 0
      for item in data.items {
        guard item.line > 0, item.start >= end, item.start < item.end, item.end <= bytes.count,
              let part = String(bytes: bytes[item.start..<item.end], encoding: .utf8) else {
          return Content(header: [Row(text: command)], footer: extras(excluding: ["command"]))
        }
        end = item.end
        let reason: String
        switch item.reason {
        case "credential": reason = appText("approval_arguments.involving_documented_sensitive_e1fd3411c")
        case "git": reason = appText("approval_arguments.involving_git_control_files_f2be5f8b8")
        case "outside": reason = appText("approval_arguments.path_beyond_working_directory_3a8bd9eaf")
        case "pipeline": reason = appText("approval_arguments.need_check_data_movements_f813ebe84")
        case "syntax": reason = appText("approval_arguments.need_check_implementation_moda_9c7f43bf3")
        case "remote": reason = tool == "ssh_exec" ? appText("approval_arguments.beyond_remote_automatic_approv_c7a7b8591") : appText("approval_arguments.beyond_chat_query_2da2c0b72")
        default: reason = appText("approval_arguments.procedures_parameters_beyond_a_0d08a68ff")
        }
        rows.append(Row(text: appText("approval_arguments.line_5f9ab5b1c", "\(item.line)", "\(reason)")))
        rows.append(Row(text: redact(part, known: known), color: .systemOrange.withAlphaComponent(0.15)))
      }
      rows += extras(excluding: ["command"])
      rows.append(Row(text: appText("approval_arguments.confirmed_group_d08b10205")))
      return Content(header: rows, lines: [Row(text: appText("approval_arguments.full_command_ca9d203b4")), Row(text: command)],
                     collapsible: true, commandContext: true)
    }
    if tool == "shell", let command = string("command") {
      return Content(header: [Row(text: command)], footer: extras(excluding: ["command"]))
    }
    if tool == "ssh_exec", let upload = fields["upload"] as? [String: Any],
       let destination = upload["path"] as? String {
      let header = extras(excluding: ["upload"]) + [Row(text: appText("approval_arguments.remote_new_file_97a67b078") + destination)]
      if let source = upload["source"] as? String {
        return Content(header: header + [Row(text: appText("approval_arguments.project_documents_98eabed79") + source)])
      }
      if let files = upload["files"] as? [String] {
        return Content(header: header + [Row(text: appText("approval_arguments.pack_up_tar_gz_5741d3b70"))],
                       lines: files.map { Row(text: $0) }, collapsible: true)
      }
    }
    if tool == "ssh_exec", let write = fields["write"] as? [String: Any],
       let destination = write["path"] as? String, let offset = write["offset"] as? NSNumber,
       let text = write["text"] as? String {
      return Content(header: extras(excluding: ["write"]) + [
        Row(text: appText("approval_arguments.remote_file_e836b296f") + destination), Row(text: appText("approval_arguments.start_offset_bytes_267cdab77", "\(offset)"))],
        lines: [Row(text: appText("approval_arguments.writing_content_0b93e5466")), Row(text: text)], collapsible: true)
    }
    if tool == "ssh_exec", let command = string("command") {
      return Content(header: extras(excluding: ["command"]) + [Row(text: command)])
    }
    if tool == "docker_remove_stopped", let name = string("name"), let id = string("container_id") {
      return Content(header: [Row(text: appText("approval_arguments.containers_3ee587ca6", "\(name)")), Row(text: appText("approval_arguments.complete_id_705bb8204", "\(id)")),
        Row(text: "docker container rm \(quoted(id))")])
    }
    if tool.hasPrefix("docker_compose_"), let path = string("compose_file") {
      let actions = ["docker_compose_up":appText("approval_arguments.start_service_18b731202"), "docker_compose_down":appText("approval_arguments.stop_remove_service_5d77084e9"),
                     "docker_compose_ps":appText("approval_arguments.view_service_410cef19d"), "docker_compose_logs":appText("approval_arguments.view_log_659875587")]
      if let action = actions[tool] {
        return Content(header: [Row(text: action), Row(text: appText("approval_arguments.compose_documentation_e9f4ce06b", "\(path)"))], footer: extras(excluding: ["compose_file"]))
      }
    }
    if tool == "exec" || tool == "host_exec" {
      let key = tool == "host_exec" ? "program" : "executable"
      if let executable = string(key), let argv = fields["argv"] as? [String] {
        let command = ([executable] + argv).map(quoted).joined(separator: " ")
        return Content(header: [Row(text: command)], footer: extras(excluding: [key, "argv"]))
      }
      if let command = string("command") { return Content(header: [Row(text: command)], footer: extras(excluding: ["command"])) }
    }
    return Content(header: [Row(text: pretty(safe))])
  }
}
