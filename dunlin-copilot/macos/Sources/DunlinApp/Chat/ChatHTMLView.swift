import AppKit
import SwiftUI
import WebKit

struct ChatHTMLView: NSViewRepresentable {
  let document: ChatHTMLDocument
  @Binding var height: CGFloat
  func makeCoordinator() -> Coordinator { Coordinator(height: $height) }
  func makeNSView(context: Context) -> WKWebView {
    let config = WKWebViewConfiguration()
    config.websiteDataStore = .nonPersistent()
    config.defaultWebpagePreferences.allowsContentJavaScript = false
    let view = ChatRenderingWebView(frame: .zero, configuration: config)
    view.onResize = { [weak coordinator = context.coordinator] view in coordinator?.layoutChanged(view) }
    view.underPageBackgroundColor = .clear
    view.navigationDelegate = context.coordinator
    context.coordinator.webView = view
    return view
  }
  func updateNSView(_ view: WKWebView, context: Context) {
    view.setAccessibilityLabel(appText("chat_html.ai_response_16a200800"))
    context.coordinator.height = $height
    guard context.coordinator.html != document.html else { return }
    context.coordinator.cancelMeasurements()
    context.coordinator.html = document.html
    context.coordinator.code = document.code
    context.coordinator.sourceID = document.sourceID
    context.coordinator.navigation = view.loadHTMLString(document.html, baseURL: nil)
  }
  static func dismantleNSView(_ view: WKWebView, coordinator: Coordinator) {
    (view as? ChatRenderingWebView)?.onResize = nil
    view.navigationDelegate = nil
    if coordinator.webView === view {
      coordinator.cancelMeasurements()
      coordinator.navigation = nil
      coordinator.webView = nil
    }
    view.stopLoading()
  }
  final class Coordinator: NSObject, WKNavigationDelegate {
    var height: Binding<CGFloat>
    var html = ""
    var code: [String] = []
    var sourceID = ""
    private var generation = 0
    private var measurements: Task<Void, Never>?
    private var measuring = false
    private var requested = false
    var navigation: WKNavigation?
    weak var webView: WKWebView?
    init(height: Binding<CGFloat>) { self.height = height }

    func cancelMeasurements() {
      generation += 1
      measurements?.cancel()
      measurements = nil
      requested = false
    }

    func webView(_ webView: WKWebView, didFinish navigation: WKNavigation!) {
      guard self.webView === webView, self.navigation === navigation else { return }
      self.navigation = nil
      layoutChanged(webView)
    }

    func layoutChanged(_ view: WKWebView) {
      guard webView === view else { return }
      cancelMeasurements()
      let width = view.bounds.width
      guard navigation == nil, !view.isLoading, width.isFinite, width > 0 else { return }
      let token = generation
      // 缩窄时滚动条可能暂时挤占正文宽度。合并同轮变化，布局稳定后只复测两次。
      measurements = Task { @MainActor [weak self, weak view] in
        for delay in [0, 100, 200] {
          if delay > 0 {
            do { try await Task.sleep(for: .milliseconds(delay)) } catch { return }
          }
          guard !Task.isCancelled, let self, let view, self.webView === view,
            self.generation == token, view.bounds.width == width else { return }
          self.measure()
        }
      }
    }

    func measure() {
      guard let view = webView, navigation == nil, !view.isLoading else { return }
      let width = view.bounds.width
      guard width.isFinite, width > 0 else { return }
      // 同一视图只允许一次在途读取，忙时仅记下最新布局还需测量。
      guard !measuring else { requested = true; return }
      measuring = true
      let token = generation
      let script = "[window.innerWidth, Math.ceil(document.querySelector('article').getBoundingClientRect().height)]"
      view.evaluateJavaScript(script, in: nil, in: .defaultClient) { [weak self, weak view] result in
        guard let self else { return }
        self.measuring = false
        if self.requested {
          self.requested = false
          self.measure()
          return
        }
        guard let view, self.webView === view, self.generation == token, self.navigation == nil,
          !view.isLoading, view.bounds.width == width,
          case .success(let value) = result, let size = value as? [NSNumber], size.count == 2,
          abs(CGFloat(size[0].doubleValue) - width) <= 1 else { return }
        let next = max(24, CGFloat(size[1].doubleValue))
        guard next.isFinite, abs(self.height.wrappedValue - next) > 1 else { return }
        self.height.wrappedValue = next
      }
    }
    func webView(_ webView: WKWebView, decidePolicyFor action: WKNavigationAction,
      decisionHandler: @escaping (WKNavigationActionPolicy) -> Void) {
      guard let url = action.request.url else { decisionHandler(.cancel); return }
      if action.navigationType == .other && url.absoluteString == "about:blank" {
        decisionHandler(.allow); return
      }
      decisionHandler(.cancel)
      guard action.navigationType == .linkActivated else { return }
      let copyPrefix = "dunlin-copy:" + sourceID + "/"
      if url.absoluteString.hasPrefix(copyPrefix),
        let index = Int(url.absoluteString.dropFirst(copyPrefix.count)), code.indices.contains(index) {
        NSPasteboard.general.clearContents()
        NSPasteboard.general.setString(code[index], forType: .string)
      } else if let link = ChatHTMLDocument.externalLink(url.absoluteString) {
        NSWorkspace.shared.open(link)
      }
    }
  }
}

private final class ChatRenderingWebView: WKWebView {
  var onResize: ((WKWebView) -> Void)?
  override func scrollWheel(with event: NSEvent) {
    if abs(event.scrollingDeltaY) >= abs(event.scrollingDeltaX) {
      nextResponder?.scrollWheel(with: event)
    } else { super.scrollWheel(with: event) }
  }
  override func setFrameSize(_ size: NSSize) {
    let previousWidth = bounds.width
    super.setFrameSize(size)
    if bounds.width != previousWidth { onResize?(self) }
  }
}

struct ChatHTMLContent: View {
  @Environment(\.chatHTMLPalette) private var palette
  @Environment(\.chatBodySize) private var bodySize
  @Environment(\.colorScheme) private var scheme
  let source: String
  var taskResult = false
  var allowsAnimation = true
  var body: some View {
    if ChatLongSource.needsPreview(source) {
      ChatLongSource(source: source)
    } else { richBody }
  }
  private var richBody: some View {
    VStack(alignment: .leading, spacing: 12) {
      if allowsAnimation, let animation = ChatHTMLAnimation(source) {
        ChatHTMLAnimationCard(animation: animation) {
          rendered([.code(language: "html", text: animation.source, closed: true)])
        }.id(animation.source)
      } else if let result = ChatTaskJSON(source), taskResult || !result.summary.isEmpty {
        if result.summary.isEmpty {
          Text(appText("chat_html.model_returned_c8dd4c407")).textSelection(.enabled)
        } else { rendered(result.summary) }
        DisclosureGroup(appText("chat_html.json_details_9fbedfb03")) { rendered(result.details) }
          .accessibilityIdentifier("chat.result.json")
      } else { rendered(nil) }
      ChatCopyButton(text: source, label: appText("chat_html.copy_answer_523864d6e"))
    }.frame(maxWidth: .infinity, alignment: .leading)
  }
  @ViewBuilder private func rendered(_ blocks: [MarkdownDocument.Block]?) -> some View {
    let document = ChatHTMLDocument(source, dark: scheme == .dark,
      fontSize: Double(bodySize), palette: palette, blocks: blocks)
    if let plain = document.plain {
      paragraph(plain).textSelection(.enabled)
    } else if let first = document.paragraphs.first {
      VStack(alignment: .leading, spacing: first.size * 0.75) {
        ForEach(document.paragraphs.indices, id: \.self) { index in
          paragraph(document.paragraphs[index])
        }
      }.background(rgb(first.background)).textSelection(.enabled)
    } else {
      MeasuredChatHTML(document: document, source: source)
    }
  }
  // 禁止把已确认的纯文本再当作本地化键或 Markdown。复制仍取原始回复。
  private func paragraph(_ plain: ChatHTMLDocument.PlainParagraph) -> some View {
    Text(verbatim: plain.text)
      .font(.system(size: plain.size)).lineSpacing(plain.size * 0.3)
      .fixedSize(horizontal: false, vertical: true)
      .frame(maxWidth: .infinity, minHeight: plain.size * 1.5, alignment: .leading)
      .foregroundStyle(rgb(plain.foreground)).background(rgb(plain.background))
      .accessibilityIdentifier("chat.plain-reply")
      .accessibilityLabel(appText("chat_html.ai_response_16a200800"))
      .accessibilityValue(Text(verbatim: plain.text))
  }
  private func rgb(_ value: UInt32) -> Color {
    Color(.sRGB, red: Double(value >> 16) / 255, green: Double((value >> 8) & 255) / 255,
          blue: Double(value & 255) / 255)
  }
}

private struct MeasuredChatHTML: View {
  let document: ChatHTMLDocument
  let source: String
  @Environment(\.chatHTMLActive) private var active
  @State private var height: CGFloat = 48
  var body: some View {
    // 远离视口的旧消息只保留测得的高度。再次接近时仍使用独立的临时网页环境，
    // 不共享内容存储。最新问答、串流和非会话宿主始终立即渲染。
    Group {
      if active {
        ChatHTMLView(document: document, height: $height)
          .accessibilityIdentifier("chat.html-reply")
      } else {
        Color.clear.accessibilityElement(children: .ignore)
          .accessibilityLabel(appText("chat_html.ai_response_16a200800"))
          .accessibilityValue(Text(verbatim: source))
      }
    }.frame(height: height)
  }
}

private struct ChatHTMLActiveKey: EnvironmentKey { static let defaultValue = true }
private struct ChatHTMLPaletteKey:EnvironmentKey {static let defaultValue:[String:String]=[:]}
extension EnvironmentValues {
  var chatHTMLActive: Bool {
    get { self[ChatHTMLActiveKey.self] }
    set { self[ChatHTMLActiveKey.self] = newValue }
  }
  var chatHTMLPalette:[String:String] {
    get {self[ChatHTMLPaletteKey.self]}
    set {self[ChatHTMLPaletteKey.self]=newValue}
  }
}
