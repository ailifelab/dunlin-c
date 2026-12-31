import Foundation
import CryptoKit

// Only host templates become markup. Original model text remains the authority
// for history, indexing, copying and subsequent requests.
struct ChatHTMLDocument {
  struct PlainParagraph {
    let text: String
    let size: Double
    let foreground: UInt32
    let background: UInt32
  }
  let plain: PlainParagraph?
  let paragraphs: [PlainParagraph]
  let html: String
  let code: [String]
  let sourceID: String
  init(_ source: String, dark: Bool, fontSize: Double, palette:[String:String] = [:],
    blocks suppliedBlocks: [MarkdownDocument.Block]? = nil) {
    let sourceID = SHA256.hash(data: Data(source.utf8)).map { String(format: "%02x", $0) }.joined()
    self.sourceID = sourceID
    var parts: [String] = [], code: [String] = []
    func appendCode(language: String, source: String, closed: Bool) {
      let index = code.count
      code.append(source)
      let svg = ["svg", "image/svg+xml"].contains(language.lowercased())
      let preview = svg && closed ? ChatSVGPreview.data(source) : nil
      let label = svg ? appText("chat_htmldocument.svg_vector_chart_ff7dbd5cc") : Self.formatLabel(language)
      let header = "<header><span>\(Self.escape(label))\(closed ? "" : Self.escape(appText("chat_htmldocument.generating_ace13f21b")))</span><a href='dunlin-copy:\(sourceID)/\(index)'>\(svg ? Self.escape(appText("chat_htmldocument.copy_source_6c9ee200f")) : Self.escape(appText("chat_htmldocument.copy_code_420c20dd9")))</a></header>"
      let escaped = "<pre><code>\(Self.escape(source))</code></pre>"
      if let preview {
        parts.append("<section class='code-block'>\(header)<figure><img alt='\(Self.escape(appText("interface.vector_preview")))' src='data:image/svg+xml;base64,\(preview.base64EncodedString())'></figure></section>")
      } else {
        let fallback = svg && closed ? "<p class='preview-note'>\(Self.escape(appText("interface.vector_source")))</p>" : ""
        parts.append("<section class='code-block'>\(header)\(fallback)\(escaped)</section>")
      }
    }
    let trimmed = source.trimmingCharacters(in: .whitespacesAndNewlines)
    let blocks = suppliedBlocks ?? (ChatSVGPreview.startsSVG(trimmed) && ChatSVGPreview.endsSVG(trimmed)
      ? [MarkdownDocument.Block.code(language: "svg", text: source, closed: true)]
      : MarkdownDocument(source).blocks)
    for block in blocks {
      switch block {
      case .paragraph(let text):
        if ChatSVGPreview.startsSVG(text) {
          appendCode(language: "svg", source: text, closed: ChatSVGPreview.endsSVG(text))
        } else { parts.append("<p>\(Self.inline(text))</p>") }
      case .heading(let level, let text): parts.append("<h\(level)>\(Self.inline(text))</h\(level)>")
      case .quote(let text): parts.append("<blockquote>\(Self.inline(text))</blockquote>")
      case .listItem(let marker, let text):
        let label = ["-", "+", "*"].contains(marker) ? "•" : marker
        parts.append("<div class='list-item'><span class='marker'>\(Self.escape(label))</span><div>\(Self.inline(text))</div></div>")
      case .rule: parts.append("<hr>")
      case .table(let header, let rows):
        let headings = header.map { "<th>\(Self.inline($0))</th>" }.joined()
        let body = rows.map { "<tr>" + $0.map { "<td>\(Self.inline($0))</td>" }.joined() + "</tr>" }.joined()
        parts.append("<div class='table-scroll'><table><thead><tr>\(headings)</tr></thead><tbody>\(body)</tbody></table></div>")
      case .code(let language, let text, let closed):
        appendCode(language: language, source: text, closed: closed)
      }
    }
    self.code = code
    let size = min(32, max(12, fontSize.isFinite ? fontSize : 14))
    func color(_ key:String,_ fallback:String)->String {
      guard let value=palette[key],value.utf8.count==7,value.first=="#",
        value.dropFirst().utf8.allSatisfy({(48...57).contains($0)||(65...70).contains($0)||(97...102).contains($0)}) else{return fallback}
      return value
    }
    let text=color("text",dark ? "#eceef2":"#202328")
    let muted=color("secondary",dark ? "#a9adb7":"#747984")
    let surface=color("surface",dark ? "#2A2E35":"#FFFFFF")
    let link=color("accent",dark ? "#78b5ff":"#1769c2")
    // 以正式解析器的输出为准。只有各段与原文转义结果逐字节相同，且段间恰好
    // 一个空行时才交给原生文本。任一段有格式、链接或预览都保留整篇网页。
    var native: [PlainParagraph] = []
    if suppliedBlocks == nil, !source.isEmpty, source.utf8.count <= 4096, (1...16).contains(parts.count),
       let foreground = UInt32(text.dropFirst(), radix: 16),
       let background = UInt32(surface.dropFirst(), radix: 16) {
      let lines = parts.count == 1 ? [source] : source.components(separatedBy: "\n\n")
      if parts.count == lines.count && zip(parts, lines).allSatisfy({ markup, line in
        !line.isEmpty && !line.contains(where: \.isNewline) &&
          markup.utf8.elementsEqual("<p>\(Self.escape(line))</p>".utf8)
      }) {
        native = lines.map { PlainParagraph(text: $0, size: size, foreground: foreground, background: background) }
      }
    }
    plain = native.count == 1 ? native[0] : nil
    paragraphs = native.count > 1 ? native : []
    html = """
    <!doctype html><html lang="\(AppLanguage.shared.code)"><head><meta charset="utf-8">
    <meta name="viewport" content="width=device-width,initial-scale=1">
    <meta http-equiv="Content-Security-Policy" content="default-src 'none'; style-src 'unsafe-inline'; script-src 'none'; img-src data:; connect-src 'none'; font-src 'none'; media-src 'none'; frame-src 'none'; object-src 'none'; base-uri 'none'; form-action 'none'">
    <style>
    :root{color-scheme:\(dark ? "dark" : "light");--text:\(text);--muted:\(muted);--line:\(dark ? "#414650" : "#e3e6ec");--code:\(dark ? "#22252b" : "#f4f6f9");--link:\(link)}
    *{box-sizing:border-box}html,body{margin:0;padding:0;background:\(surface)}body{font-family:-apple-system,BlinkMacSystemFont,sans-serif;font-size:\(size)px;color:var(--text);line-height:1.5;overflow-wrap:anywhere;-webkit-user-select:text}article>:first-child{margin-top:0}article>:last-child{margin-bottom:0}p{margin:0 0 .75em;white-space:pre-wrap}h1,h2,h3,h4,h5,h6{line-height:1.4;font-weight:650;margin:1.2em 0 .4em}h1{font-size:1.4em}h2{font-size:1.22em}h3{font-size:1.1em}h4,h5,h6{font-size:1em}a{color:var(--link);text-decoration:none}a:hover{text-decoration:underline}blockquote{margin:14px 0;padding:4px 14px;border-left:3px solid var(--line);color:var(--muted);white-space:pre-wrap}.list-item{display:flex;gap:10px;margin:3px 0}.marker{flex:none;min-width:20px;color:var(--muted)}.list-item>div{min-width:0;white-space:pre-wrap}hr{border:0;border-top:1px solid var(--line);margin:20px 0}code{font-family:ui-monospace,SFMono-Regular,Menlo,monospace;font-size:.93em}p code,td code,li code{background:var(--code);padding:2px 5px;border-radius:4px}.code-block{margin:.85em 0;border:1px solid var(--line);border-radius:10px;overflow:hidden;background:var(--code)}.code-block header{display:flex;justify-content:space-between;gap:16px;padding:9px 13px;border-bottom:1px solid var(--line);font-size:12px;color:var(--muted)}pre{margin:0;padding:14px;white-space:pre;overflow:auto;max-height:420px;line-height:1.55}.table-scroll{overflow:auto;margin:.85em 0;border:1px solid var(--line);border-radius:9px}table{width:100%;border-collapse:collapse;font-size:.92em}th,td{text-align:left;vertical-align:top;padding:10px 14px;min-width:110px;border-bottom:1px solid var(--line)}th{font-weight:600;background:var(--code)}tbody tr:last-child td{border-bottom:0}strong{font-weight:650}
    figure{margin:0;padding:14px;background:var(--code)}figure img{display:block;width:auto;height:auto;max-width:100%;max-height:400px;margin:auto}.preview-note{margin:0;padding:9px 13px;color:var(--muted);font-size:12px}
    </style></head><body><article>\(parts.joined())</article></body></html>
    """
  }
  static func escape(_ text: String) -> String {
    text.replacingOccurrences(of: "&", with: "&amp;").replacingOccurrences(of: "<", with: "&lt;")
      .replacingOccurrences(of: ">", with: "&gt;").replacingOccurrences(of: "\"", with: "&quot;")
      .replacingOccurrences(of: "'", with: "&#39;")
  }
  private static func formatLabel(_ language: String) -> String {
    switch language.lowercased() {
    case "md", "markdown": return appText("chat_htmldocument.markdown_document_7907b1e05")
    case "txt", "text", "plaintext": return appText("chat_htmldocument.txt_plain_text_9cff1e772")
    case "csv": return appText("chat_htmldocument.csv_table_b03159187")
    case "tsv": return appText("chat_htmldocument.tsv_table_2ad105343")
    case "json", "application/json": return appText("chat_htmldocument.json_documents_69763ac85")
    case "yaml", "yml": return appText("chat_htmldocument.yaml_document_2e057c036")
    case "xml": return appText("chat_htmldocument.xml_source_83bc1cd68")
    case "html", "htm": return appText("chat_htmlanimation.html_source_b2d92a2e1")
    default: return language.isEmpty ? appText("chat_htmldocument.code_e6f04ffba") : language
    }
  }
  static func externalLink(_ text: String) -> URL? {
    guard let url = URL(string: text), let scheme = url.scheme?.lowercased(),
      ["https", "http"].contains(scheme), url.host?.isEmpty == false,
      url.user == nil, url.password == nil else { return nil }
    return url
  }
  // Foundation's extended bare-URL parser can consume emphasis delimiters and
  // full-width prose punctuation. Add explicit autolink boundaries where
  // needed, leaving inline code and authored links to the Markdown parser.
  private static let urlBoundaries = try! NSRegularExpression(
    pattern: #"(`+)[\s\S]*?\1(?!`)|\*\*\[(https?://[^\s<>\[\]*\\（）。，、；：！？]+)\\\*\\\*([^\]\s]+)\]\(\2\*\*\3\)|\[[^\n\]]*\]\([^\n]*?\)|<[^\n<>]+>|(?<![\w\\])(?:\*\*)?(https?://[^\s<>\[\]*\\（）。，、；：！？]+)(?=\*\*|[（）。，、；：！？])"#)
  private static func boundedURLs(_ text: String) -> String {
    var output = ""
    var start = text.startIndex
    for match in urlBoundaries.matches(in: text, range: NSRange(text.startIndex..., in: text)) {
      guard let range = Range(match.range, in: text) else { continue }
      if let url = Range(match.range(at: 2), in: text),
        let suffix = Range(match.range(at: 3), in: text), externalLink(String(text[url])) != nil {
        output += text[start..<range.lowerBound] + "**<" + text[url] + ">**" + text[suffix]
      } else if let url = Range(match.range(at: 4), in: text), externalLink(String(text[url])) != nil {
        output += text[start..<url.lowerBound] + "<" + text[url] + ">"
      } else { continue }
      start = range.upperBound
    }
    return output + text[start...]
  }
  private static func inline(_ text: String) -> String {
    guard let attributed = try? AttributedString(markdown: boundedURLs(text),
      options: .init(interpretedSyntax: .inlineOnlyPreservingWhitespace)) else { return escape(text) }
    return attributed.runs.map { run in
      var content = escape(String(attributed.characters[run.range]))
      let intent = run.inlinePresentationIntent ?? []
      if intent.contains(.code) { content = "<code>\(content)</code>" }
      if intent.contains(.stronglyEmphasized) { content = "<strong>\(content)</strong>" }
      if intent.contains(.emphasized) { content = "<em>\(content)</em>" }
      if intent.contains(.strikethrough) { content = "<s>\(content)</s>" }
      if let link = run.link, externalLink(link.absoluteString) != nil {
        content = "<a href='\(escape(link.absoluteString))' rel='noreferrer noopener'>\(content)</a>"
      }
      return content
    }.joined()
  }
}

struct ChatTaskJSON {
  let summary: [MarkdownDocument.Block]
  let details: [MarkdownDocument.Block]

  init?(_ source: String) {
    let trimmed = source.trimmingCharacters(in: .whitespacesAndNewlines)
    if (trimmed.first == "{" || trimmed.first == "["),
      (try? JSONSerialization.jsonObject(with: Data(trimmed.utf8))) != nil {
      summary = []
      details = [.code(language: "json", text: source, closed: true)]
      return
    }
    var summary: [MarkdownDocument.Block] = [], details: [MarkdownDocument.Block] = []
    for block in MarkdownDocument(source).blocks {
      if case .code(let language, _, true) = block,
        ["json", "application/json"].contains(language.lowercased()) { details.append(block) }
      else { summary.append(block) }
    }
    guard !details.isEmpty else { return nil }
    self.summary = summary
    self.details = details
  }
}

struct ChatHTMLAnimation {
  let source: String
  private let language: String?
  private let content: String

  init?(_ reply: String) {
    guard reply.utf8.count <= 64 * 1024 else { return nil }
    let blocks = MarkdownDocument(reply).blocks
    let html: String
    if blocks.count == 1, case .code(let language, let body, true) = blocks[0],
      ["html", "htm", "text/html"].contains(language.lowercased()) {
      html = body
    } else { html = reply }
    let trimmed = html.trimmingCharacters(in: .whitespacesAndNewlines)
    let lower = trimmed.lowercased()
    guard lower.hasSuffix("</html>"), lower.contains("<canvas"), lower.contains("<script"),
      html.contains("requestAnimationFrame"),
      let head = trimmed.prefixMatch(
        of: #/(?i)(?:<!doctype\s+html\s*>\s*)?<html(?:\s+lang\s*=\s*(?<lang>"[A-Za-z0-9-]{0,63}"|'[A-Za-z0-9-]{0,63}'|[A-Za-z0-9-]{1,63}))?\s*>\s*<head\s*>/#
      ) else { return nil }
    let language = head.output.lang.map { $0.trimmingCharacters(in: CharacterSet(charactersIn: "\"'")) }
    if let language, !language.isEmpty,
       language.wholeMatch(of: #/[A-Za-z]{1,8}(?:-[A-Za-z0-9]{1,8})*/#) == nil { return nil }
    source = html
    self.language = language
    content = String(trimmed[head.range.upperBound...])
  }

  // srcdoc receives an opaque origin. Only this isolated document can run
  // inline code, and it inherits the wrapper's resource policy.
  var playerDocument: String {
    let blocked = "default-src 'none'; script-src 'unsafe-inline'; style-src 'unsafe-inline'; img-src data:; "
      + "connect-src 'none'; worker-src 'none'; object-src 'none'; base-uri 'none'; form-action 'none'"
    let safety = """
    <script>(() => {
      for (const name of ['RTCPeerConnection', 'webkitRTCPeerConnection', 'RTCDataChannel', 'WebTransport']) {
        for (let scope = window; scope; scope = Object.getPrototypeOf(scope)) {
          if (scope === window || Object.hasOwn(scope, name)) {
            Object.defineProperty(scope, name, {value: undefined, configurable: false, writable: false});
          }
        }
      }
    })()</script>
    """
    let lang = language.map { " lang='\(ChatHTMLDocument.escape($0))'" } ?? ""
    let inner = "<!doctype html><html\(lang)><head><meta charset='utf-8'>"
      + "<meta http-equiv='Content-Security-Policy' content=\"\(blocked); frame-src 'none'\">"
      + "<meta http-equiv='x-dns-prefetch-control' content='off'>" + safety + content
    return """
    <!doctype html><html><head><meta charset="utf-8">
    <meta http-equiv="Content-Security-Policy" content="\(blocked); frame-src about:">
    <style>html,body,iframe{margin:0;width:100%;height:100%;border:0;display:block;overflow:hidden;background:#121826}</style>
    </head><body><iframe title="\(ChatHTMLDocument.escape(appText("interface.html_animation")))" sandbox="allow-scripts" referrerpolicy="no-referrer"
    allow="camera 'none'; microphone 'none'; geolocation 'none'; clipboard-read 'none'; clipboard-write 'none'"
    srcdoc="\(ChatHTMLDocument.escape(inner))"></iframe></body></html>
    """
  }
}

// Produce a standalone image from a small, passive SVG dialect. The preview
// never uses the original document as active HTML or as a navigable URL.
private final class ChatSVGPreview: NSObject, XMLParserDelegate {
  private static let namespace = "http://www.w3.org/2000/svg"
  private static let elements: Set<String> = [
    "g", "defs", "title", "desc", "rect", "circle", "ellipse", "line", "polyline", "polygon", "path",
    "text", "tspan", "linearGradient", "radialGradient", "stop", "clipPath"
  ]
  private static let attributes: Set<String> = [
    "id", "viewBox", "width", "height", "preserveAspectRatio", "x", "y", "cx", "cy", "r", "rx", "ry",
    "x1", "y1", "x2", "y2", "fx", "fy", "fr", "d", "points", "transform", "fill", "fill-rule",
    "fill-opacity", "stroke", "stroke-width", "stroke-opacity", "stroke-linecap", "stroke-linejoin",
    "stroke-miterlimit", "stroke-dasharray", "stroke-dashoffset", "opacity", "clip-path", "clip-rule",
    "clipPathUnits", "gradientUnits", "gradientTransform", "spreadMethod", "offset", "stop-color",
    "stop-opacity", "font-size", "font-weight", "text-anchor", "dominant-baseline", "dx", "dy"
  ]
  private static let localPaint = #/url\(#[A-Za-z_][A-Za-z0-9_.-]*\)/#
  private var depth = 0
  private var count = 0
  private var valid = true
  private var result = ""

  static func startsSVG(_ source: String) -> Bool {
    source.hasPrefix("<svg") && source.dropFirst(4).first.map { $0.isWhitespace || $0 == ">" } == true
  }
  static func endsSVG(_ source: String) -> Bool {
    source.hasSuffix("</svg>") || source.hasSuffix("/>")
  }
  static func data(_ source: String) -> Data? {
    guard source.utf8.count <= 96 * 1024, !source.contains("<!"), !source.contains("<?") else { return nil }
    let reader = ChatSVGPreview()
    let xml = XMLParser(data: Data(source.utf8))
    xml.shouldResolveExternalEntities = false
    xml.delegate = reader
    guard xml.parse(), reader.valid, reader.depth == 0, reader.count > 0 else { return nil }
    return Data(reader.result.utf8)
  }
  func parser(_ parser: XMLParser, didStartElement element: String, namespaceURI: String?,
    qualifiedName: String?, attributes: [String: String]) {
    count += 1
    guard count <= 600, depth < 32,
      depth == 0 ? count == 1 && element == "svg" : Self.elements.contains(element) else {
      valid = false; parser.abortParsing(); return
    }
    var tag = "<\(element)"
    if depth == 0 { tag += " xmlns=\"\(Self.namespace)\"" }
    for (key, value) in attributes.sorted(by: { $0.key < $1.key }) {
      if depth == 0, key == "xmlns", value == Self.namespace { continue }
      guard Self.attributes.contains(key), !value.contains("\\"), !value.contains("/"),
        !value.lowercased().contains("url") || (key == "fill" || key == "stroke" || key == "clip-path")
          && value.wholeMatch(of: Self.localPaint) != nil else {
        valid = false; parser.abortParsing(); return
      }
      tag += " \(key)=\"\(ChatHTMLDocument.escape(value))\""
    }
    result += tag + ">"
    depth += 1
  }
  func parser(_ parser: XMLParser, foundCharacters string: String) {
    if depth > 0 { result += ChatHTMLDocument.escape(string) }
  }
  func parser(_ parser: XMLParser, didEndElement element: String, namespaceURI: String?, qualifiedName: String?) {
    depth -= 1
    result += "</\(element)>"
  }
}
