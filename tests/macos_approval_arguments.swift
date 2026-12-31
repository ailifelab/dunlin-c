import AppKit
import Foundation

private struct CheckFailure: Error, CustomStringConvertible {
  let description: String
}

@main struct ApprovalArgumentsChecks {
  @MainActor static func require(_ condition: @autoclosure () -> Bool, _ message: String) throws {
    if !condition() { throw CheckFailure(description: message) }
  }

  @MainActor static func descendants(_ view: NSView) -> [NSView] {
    [view] + view.subviews.flatMap(descendants)
  }

  @MainActor static func textView(_ view: NSView) throws -> NSTextView {
    let views = descendants(view).compactMap { $0 as? NSTextView }
    try require(views.count == 1, "expected one actual production NSTextView")
    return views[0]
  }

  static func json(_ value: [String: Any]) throws -> String {
    String(decoding: try JSONSerialization.data(withJSONObject: value, options: [.sortedKeys]), as: UTF8.self)
  }

  @MainActor static func make(_ tool: String, _ fields: [String: Any], width: CGFloat = 460,
                             height: CGFloat = 220) throws -> ApprovalArgumentsView {
    let view = ApprovalArgumentsView(tool: tool, arguments: try json(fields), width: width, height: height)
    view.appearance = NSAppearance(named: .aqua)
    view.layoutSubtreeIfNeeded()
    return view
  }

  @MainActor static func display(_ view: NSView) -> String {
    descendants(view).compactMap { item -> String? in
      if let text = item as? NSTextView { return text.string }
      if let field = item as? NSTextField { return field.stringValue }
      if let button = item as? NSButton, !button.isHidden { return button.title }
      return nil
    }.joined(separator: "\n")
  }

  @MainActor static func colored(_ text: NSTextView, _ literal: String, expected: NSColor) throws {
    guard let storage = text.textStorage else { throw CheckFailure(description: "missing text storage") }
    let range = (storage.string as NSString).range(of: literal)
    try require(range.location != NSNotFound, "missing decoded diff row \(literal.debugDescription)")
    var covered = 0
    storage.enumerateAttribute(.backgroundColor, in: range) { value, span, _ in
      if let color = (value as? NSColor)?.usingColorSpace(.deviceRGB),
         let wanted = expected.usingColorSpace(.deviceRGB),
         abs(color.redComponent - wanted.redComponent) < 0.001,
         abs(color.greenComponent - wanted.greenComponent) < 0.001,
         abs(color.blueComponent - wanted.blueComponent) < 0.001,
         abs(color.alphaComponent - wanted.alphaComponent) < 0.001 {
        covered += span.length
      }
    }
    try require(covered == range.length, "diff background missing from characters or newline")
  }

  @MainActor static func fullRowPixels(_ text: NSTextView) throws {
    guard let bitmap = text.bitmapImageRepForCachingDisplay(in: text.bounds) else {
      throw CheckFailure(description: "headless bitmap backing unavailable")
    }
    text.cacheDisplay(in: text.bounds, to: bitmap)
    func tint(_ color: NSColor?, red: Bool) -> Bool {
      guard let color = color?.usingColorSpace(.deviceRGB) else { return false }
      return red ? color.redComponent > color.greenComponent + 0.025 && color.redComponent > color.blueComponent + 0.025
        : color.greenComponent > color.redComponent + 0.025 && color.greenComponent > color.blueComponent + 0.025
    }
    let scale = CGFloat(bitmap.pixelsWide) / text.bounds.width
    let near = min(Int(20 * scale), bitmap.pixelsWide - 1)
    let far = max(near + 1, bitmap.pixelsWide - Int(24 * scale))
    print("actual bitmap \(bitmap.pixelsWide)x\(bitmap.pixelsHigh), text points \(text.bounds.size), scale \(scale)")
    for red in [true, false] {
      let rows = (0..<bitmap.pixelsHigh).filter { tint(bitmap.colorAt(x: near, y: $0), red: red) }
      try require(!rows.isEmpty, "headless drawing did not expose a \(red ? "red" : "green") row")
      try require(rows.contains { tint(bitmap.colorAt(x: far, y: $0), red: red) },
                  "\(red ? "red" : "green") background stops at glyphs instead of filling the row")
    }
  }

  @MainActor static func diff(_ alias: Bool) throws {
    let hash = "0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef"
    let fields: [String: Any] = alias
      ? ["file_path": "public/photo-viewer.js", "old_string": "old-one\nold-two\n",
         "new_string": "new一\nnew二\n", "expected_sha256": hash, "note": "owned extra"]
      : ["path": "public/photo-viewer.js", "old_text": "old-one\nold-two\n",
         "new_text": "new一\nnew二\n", "expected_sha256": hash, "note": "owned extra"]
    let view = try make(alias ? "edit" : "patch_file", fields)
    let text = try textView(view), shown = display(view)
    try require(shown.contains("public/photo-viewer.js") && shown.contains("owned extra"), "lost path or extra consent arguments")
    try require(shown.contains("01234567") && !shown.contains("012345678") && !shown.contains(hash), "expected SHA is not limited to eight characters")
    try require(text.string.contains("-old-one\n-old-two\n+new一\n+new二\n"), "diff order, signs or decoded line boundaries incorrect")
    try require(!text.string.contains("\\n"), "escaped JSON diff shown instead of decoded lines")
    for row in ["-old-one\n", "-old-two\n"] {
      try colored(text, row, expected: .systemRed.withAlphaComponent(0.14))
    }
    for row in ["+new一\n", "+new二\n"] {
      try colored(text, row, expected: .systemGreen.withAlphaComponent(0.14))
    }
    try require(text.isSelectable && !text.isEditable, "approval diff must be selectable and read-only")
    try fullRowPixels(text)
  }

  @MainActor static func multiline() throws {
    let first = "echo '海🌊;&&'\nls\n"
    let a = "reboot", gap = "\npwd\n", b = "unknown --token veryPrivate"
    let source = first + a + gap + b
    let body = try json(["command": source, "target": "owned"])
    let items = [["line":3,"start":first.utf8.count,"end":(first+a).utf8.count,"reason":"remote"],
                 ["line":5,"start":(first+a+gap).utf8.count,"end":source.utf8.count,"reason":"remote"]]
    let review = try json(["total":5,"items":items])
    let view = ApprovalArgumentsView(tool:"ssh_exec", arguments:body, width:535, review:review)
    let text = try textView(view)
    try require(text.string.contains("第 3 行") && text.string.contains("第 5 行") &&
      text.string.contains(a) && text.string.contains("unknown") && text.string.contains("owned") &&
      !text.string.contains("veryPrivate") && !text.string.contains("pwd") && !text.string.contains("🌊"), "focus or redaction")
    let button = descendants(view).compactMap { $0 as? NSButton }.first { !$0.isHidden }
    try require(button != nil, "missing complete command")
    button?.performClick(nil)
    try require(text.string.contains("🌊") && text.string.contains("pwd") && !text.string.contains("veryPrivate"), "expand")
    button?.performClick(nil)
    try require(!text.string.contains("pwd"), "collapse")
    let spoof = try make("shell", ["command":source,"commandReview":review])
    let full = try textView(spoof)
    try require(full.string.contains("pwd"), "model must not supply a projection")
  }

  @MainActor static func writePreview() throws {
    let lines = (1...25).map { String(format: "row-%02d", $0) + " 海🌊" }
    let body = lines.joined(separator: "\n") + "\n"
    for alias in [false, true] {
      let fields: [String: Any] = alias
        ? ["file_path": "out/你好.txt", "content": body, "expected_sha256": "new"]
        : ["path": "out/你好.txt", "text": body, "expected_sha256": "new"]
      let view = try make(alias ? "write" : "write_file", fields)
      let text = try textView(view)
      let buttons = descendants(view).compactMap { $0 as? NSButton }.filter { !$0.isHidden }
      try require(buttons.count == 1, "long write needs one visible expansion button")
      let button = buttons[0], collapsedTitle = button.title
      try require(display(view).contains("\(body.utf8.count) 字节") && display(view).contains("25 行"), "wrong original UTF-8 byte or line count")
      try require(text.string.contains(lines[0]) && text.string.contains(lines[19]) && !text.string.contains(lines[20]), "write preview must stop after exactly 20 decoded lines")
      button.performClick(nil)
      view.layoutSubtreeIfNeeded()
      try require(text.string.contains(lines[24]) && button.title != collapsedTitle, "NSButton did not expand the actual production write preview")
      button.performClick(nil)
      view.layoutSubtreeIfNeeded()
      try require(!text.string.contains(lines[20]) && button.title == collapsedTitle, "NSButton did not collapse back to 20 lines")
    }
    let short = try make("write_file", ["path": "out/short.txt", "text": lines.prefix(20).joined(separator: "\n")])
    let shortText = try textView(short)
    try require(shortText.string.contains(lines[19]), "exactly twenty lines were truncated")
    try require(descendants(short).compactMap { $0 as? NSButton }.allSatisfy(\.isHidden),
                "exactly twenty lines should not offer an expansion button")
  }

  @MainActor static func execArguments() throws {
    let view = try make("exec", ["executable": "/usr/bin/printf", "argv": ["%s\n", "a b", "", "a'b", "x;y", "literal\\n"]])
    let text = try textView(view)
    try require(text.string.contains("/usr/bin/printf") && text.string.contains("'a b'") && text.string.contains("''"), "exec lost literal argv boundaries or empty argument")
    try require(text.string.contains("'a'\"'\"'b'") && text.string.contains("'x;y'"), "exec arguments could be mistaken for shell syntax")
    try require(text.string.contains("literal\\n") && !text.string.contains("\"argv\""), "exec must render decoded command, preserving literal backslashes")
  }

  @MainActor static func shellCommand() throws {
    let command = "printf '%s\\n' 'two words';\nprintf '%s' '海🌊'"
    let view = try make("shell", ["command": command, "reason": "owned rationale"])
    let text = try textView(view)
    try require(text.string.hasPrefix(command + "\n"), "shell command not displayed as the exact decoded literal")
    try require(text.string.contains("owned rationale") && !text.string.contains("\"command\""), "shell extras lost or raw JSON shown")
  }

  @MainActor static func genericJSON() throws {
    let view = try make("owned_unknown", ["zeta": ["path": "a/b", "url": "https://example.invalid/a/b"], "alpha": [1, 2]])
    let text = try textView(view).string
    try require(text.contains("https://example.invalid/a/b") && !text.contains("\\/"), "generic slash escaping reduced readability")
    guard let first = text.range(of: "\"alpha\""), let last = text.range(of: "\"zeta\"") else {
      throw CheckFailure(description: "generic JSON lost keys")
    }
    try require(first.lowerBound < last.lowerBound && text.contains("\n  "), "generic JSON is not stable pretty JSON")
    let parsed = try JSONSerialization.jsonObject(with: Data(text.utf8)) as? [String: Any]
    try require(parsed?["alpha"] as? [Int] == [1, 2], "generic JSON changed non-secret values")
  }

  @MainActor static func redaction() throws {
    let keys = ["apiKey", "API_KEY", "Api-Key", "token", "access_token", "refresh-token", "clientSecret", "client_secret", "secret", "Authorization", "password"]
    for (index, key) in keys.enumerated() {
      let secret = "OWNED_KEY_\(index)_VALUE", nested = "OWNED_ARRAY_\(index)_VALUE"
      let view = try make("owned_unknown", ["outer": [key: secret, "duplicate": secret],
                                           "array": [[key: nested]], "safe": "ordinary remains"])
      let shown = display(view)
      try require(!shown.contains(secret) && !shown.contains(nested) && shown.contains("******"), "recursive key/duplicate redaction failed for \(key)")
      try require(shown.contains("ordinary remains"), "redaction removed unrelated content")
    }
    let embedded = [
      ("TOKEN=OWNED_ASSIGNMENT", "OWNED_ASSIGNMENT"),
      ("api_key='OWNED KEY VALUE'", "OWNED KEY VALUE"),
      ("--token=\"OWNED FLAG VALUE\"", "OWNED FLAG VALUE"),
      ("--client-secret 'OWNED CLIENT VALUE'", "OWNED CLIENT VALUE")
    ]
    for (value, secret) in embedded {
      for tool in ["owned_unknown", "shell"] {
        let view = try make(tool, tool == "shell" ? ["command": "echo visible; " + value] : ["message": "visible " + value])
        try require(!display(view).contains(secret) && display(view).contains("visible"), "embedded assignment/flag leaked in \(tool)")
      }
    }
    let exec = try make("exec", ["executable": "/usr/bin/owned", "argv": ["--token", "OWNED_EXEC_TOKEN"]])
    try require(!display(exec).contains("OWNED_EXEC_TOKEN"), "separate exec --token argv leaked")
    let joined = try make("exec", ["executable": "/usr/bin/owned", "argv": ["--token=OWNED_SINGLE_FLAG UNIQUE_SECRET_TAIL"]])
    print("synthetic combined-flag display: \(display(joined).debugDescription)")
    try require(!display(joined).contains("OWNED_SINGLE_FLAG") && !display(joined).contains("UNIQUE_SECRET_TAIL"),
                "single --token=value argv leaked the secret after an embedded space")
  }

  @MainActor static func malformed() throws {
    for raw in ["{\"token\":\"OWNED_MALFORMED_SECRET\"", "not-json OWNED_RAW_PAYLOAD", "{broken: OWNED_RAW_PAYLOAD}"] {
      let view = ApprovalArgumentsView(tool: "shell", arguments: raw, width: 440)
      let shown = display(view)
      try require(!shown.contains("OWNED_") && !shown.contains(raw), "malformed raw arguments were displayed")
      try require(!shown.isEmpty, "malformed input needs an explanation")
    }
  }

  @MainActor static func authorizationHeaders() throws {
    let secret = "OWNED_HEADER_CREDENTIAL"
    for value in ["Authorization: Bearer " + secret + "\nvisible next line",
                  "Authorization=Basic " + secret + "\nvisible next line",
                  "'Authorization': 'Bearer " + secret + "'\nvisible next line"] {
      for tool in ["owned_unknown", "patch_file", "exec"] {
        let view = try make(tool, ["note": value])
        let shown = display(view)
        try require(!shown.contains(secret) && !shown.contains("Bearer") && !shown.contains("Basic"),
                    "Authorization scheme or credential leaked through \(tool) generic fallback")
        try require(shown.contains("visible next line"), "Authorization redaction crossed a header newline")
      }
    }
    let command = "curl --header 'X-Request-ID: visible-id' --header 'Authorization: Bearer " + secret + "'"
    for tool in ["shell", "exec"] {
      let view = try make(tool, ["command": command])
      try require(!display(view).contains(secret) && display(view).contains("visible-id"),
                  "command Authorization leaked or unrelated earlier header vanished")
    }
    let argv = try make("exec", ["executable": "/usr/bin/curl",
                                "argv": ["--header", "Authorization: Bearer " + secret,
                                         "https://owned.invalid/public-target"]])
    print("synthetic header argv display: \(display(argv).debugDescription)")
    try require(!display(argv).contains(secret), "exec header argv credential leaked")
    try require(display(argv).contains("https://owned.invalid/public-target"),
                "Authorization redaction erased the following non-secret exec argv")
    let maskedPrefix = try make("exec", ["executable": "/usr/bin/curl",
                                        "argv": ["--header", "Authorization: ****** OWNED_MASK_PREFIX_SECRET",
                                                 "https://owned.invalid/masked-prefix-target"]])
    print("synthetic untrusted-mask header display: \(display(maskedPrefix).debugDescription)")
    try require(!display(maskedPrefix).contains("OWNED_MASK_PREFIX_SECRET"),
                "untrusted ****** prefix bypassed Authorization redaction")
    try require(display(maskedPrefix).contains("https://owned.invalid/masked-prefix-target"),
                "untrusted-mask redaction erased the following non-secret exec argv")
    let benign = try make("owned_unknown", ["note": "Bearer is a word; X-Request-ID: ordinary-visible"])
    try require(display(benign).contains("Bearer is a word") && display(benign).contains("ordinary-visible"),
                "ordinary non-Authorization text was treated as a credential")
  }

  @MainActor static func keyCollisions() throws {
    let fields: [String: Any] = ["secret": "KEY_SECRET_A", "token": "KEY_SECRET_B",
                                "KEY_SECRET_A": "kept-A", "KEY_SECRET_B": "kept-B",
                                "******": "kept-C", "****** [2]": "kept-D"]
    let first = try make("owned_unknown", fields)
    let shown = try textView(first).string
    let object = try JSONSerialization.jsonObject(with: Data(shown.utf8)) as? [String: String]
    try require(object?.count == fields.count, "redacted JSON key collision discarded an original entry")
    let retained = object?.filter { $0.key.hasPrefix("******") } ?? [:]
    try require(Set(retained.values) == Set(["kept-A", "kept-B", "kept-C", "kept-D"]),
                "redacted/colliding JSON keys discarded or changed non-secret values")
    try require(Set(retained.keys) == Set(["******", "****** [2]", "****** [3]", "****** [4]"]),
                "key-collision disambiguation did not preserve an existing suffixed key")
    try require(!shown.contains("KEY_SECRET_A") && !shown.contains("KEY_SECRET_B"), "collision handling restored secret keys")
    let reversed = #"{"token":"KEY_SECRET_B","secret":"KEY_SECRET_A","KEY_SECRET_B":"kept-B","KEY_SECRET_A":"kept-A","****** [2]":"kept-D","******":"kept-C"}"#
    let second = ApprovalArgumentsView(tool: "owned_unknown", arguments: reversed, width: 460)
    let secondText = try textView(second)
    try require(secondText.string == shown, "redacted key disambiguation depends on input key order")
  }

  @MainActor static func layout() throws {
    let body = (1...120).map { "line-\($0) " + String(repeating: "long-word ", count: 15) }.joined(separator: "\n")
    let view = try make("patch_file", ["path": "out/file.txt", "old_text": body, "new_text": "new"], width: 440, height: 190)
    let text = try textView(view)
    guard let scroll = descendants(view).compactMap({ $0 as? NSScrollView }).first else {
      throw CheckFailure(description: "long arguments have no actual NSScrollView")
    }
    try require(scroll.hasVerticalScroller && text.isSelectable && !text.isEditable, "arguments are not scrollable, selectable and read-only")
    for width: CGFloat in [260, 680, 360] {
      view.setFrameSize(NSSize(width: width, height: 190))
      view.layoutSubtreeIfNeeded()
      try require(abs(scroll.frame.width - width) < 1, "scroll viewport did not follow approval-view resize")
      try require(abs(text.frame.width - scroll.contentSize.width) < 1, "text document width did not follow viewport")
      try require(text.frame.height > scroll.contentSize.height, "long content was clipped instead of scrollable")
      try require(scroll.frame.minY >= 0 && scroll.frame.maxY <= view.bounds.height + 1, "scroll viewport escaped view bounds")
    }
    scroll.contentView.scroll(to: NSPoint(x: 0, y: text.frame.height - scroll.contentSize.height))
    scroll.reflectScrolledClipView(scroll.contentView)
    try require(scroll.contentView.bounds.minY > 0, "actual clip view cannot scroll to later lines")
  }

  @MainActor static func main() {
    AppLanguage.shared.apply("zh-Hans")
    NSApplication.shared.setActivationPolicy(.prohibited)
    do {
      try require(CommandLine.arguments.count == 2, "exactly one named case required")
      let name = CommandLine.arguments[1]
      switch name {
      case "patch": try diff(false)
      case "edit-alias": try diff(true)
      case "write": try writePreview()
      case "broker":
        let host = try make("host_exec", ["program": "/usr/local/bin/docker", "argv":["image","rm","sha256:abc"]])
        try require(display(host).contains("/usr/local/bin/docker image rm sha256:abc") && !display(host).contains("\"argv\""), "raw broker JSON")
        let hidden = try make("host_exec", ["program": "/usr/bin/owned", "argv":["a b","--token","SECRET_TAIL"]])
        try require(display(hidden).contains("'a b'") && !display(hidden).contains("SECRET_TAIL"), "host argv quoting or secret")
        let ssh = try make("ssh_exec", ["target":"host1","command":"uname -a","timeout_ms":900])
        try require(display(ssh).contains("host1") && display(ssh).contains("uname -a") && !display(ssh).contains("{"), "raw ssh JSON")
        let stopped = try make("docker_remove_stopped", ["name":"owned","container_id":"abc"])
        try require(display(stopped).contains("owned") && display(stopped).contains("abc") && !display(stopped).contains("{"), "raw container JSON")
      case "exec": try execArguments()
      case "shell": try shellCommand()
      case "multiline": try multiline()
      case "generic": try genericJSON()
      case "secrets": try redaction()
      case "malformed": try malformed()
      case "headers": try authorizationHeaders()
      case "key-collision": try keyCollisions()
      case "layout": try layout()
      default: throw CheckFailure(description: "unknown case \(name)")
      }
      print("PASS \(name): exact production ApprovalArgumentsView, no window or tool execution")
    } catch {
      fputs("FAIL \(error)\n", stderr)
      exit(1)
    }
  }
}
