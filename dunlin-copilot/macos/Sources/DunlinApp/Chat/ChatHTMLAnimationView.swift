import AppKit
import SwiftUI
import WebKit

struct ChatHTMLAnimationCard<Source: View>: View {
  let animation: ChatHTMLAnimation
  @ViewBuilder let sourceView: () -> Source
  @State private var playing = false
  @State private var problem: String?

  var body: some View {
    VStack(alignment: .leading, spacing: 12) {
      HStack {
        Label(appText("interface.html_animation"), systemImage: "play.rectangle").font(.headline)
        Spacer()
        Button(playing ? appText("common.stop") : appText("chat_htmlanimation.play_c3396195e")) {
          problem = nil
          playing.toggle()
        }.accessibilityIdentifier("chat.animation.toggle")
      }
      if playing {
        ChatHTMLAnimationPlayer(html: animation.playerDocument, problem: $problem)
          .frame(height: 380)
          .clipShape(RoundedRectangle(cornerRadius: 8))
          .accessibilityIdentifier("chat.animation.player")
        if let problem { Text(problem).font(.callout).foregroundStyle(.secondary) }
      }
      DisclosureGroup(appText("chat_htmlanimation.html_source_b2d92a2e1"), content: sourceView)
        .accessibilityIdentifier("chat.animation.source")
    }.padding(12).background(.quaternary.opacity(0.35), in: RoundedRectangle(cornerRadius: 10))
      .onDisappear { playing = false }
  }
}

struct ChatHTMLAnimationPlayer: NSViewRepresentable {
  let html: String
  @Binding var problem: String?

  func makeCoordinator() -> Coordinator { Coordinator(problem: $problem) }

  func makeNSView(context: Context) -> WKWebView {
    let configuration = WKWebViewConfiguration()
    configuration.websiteDataStore = .nonPersistent()
    configuration.defaultWebpagePreferences.allowsContentJavaScript = true
    configuration.preferences.javaScriptCanOpenWindowsAutomatically = false
    configuration.mediaTypesRequiringUserActionForPlayback = .all
    let player = WKWebView(frame: .zero, configuration: configuration)
    player.navigationDelegate = context.coordinator
    context.coordinator.load(html, in: player)
    return player
  }

  func updateNSView(_ view: WKWebView, context: Context) {
    context.coordinator.problem = $problem
    if context.coordinator.html != html { context.coordinator.load(html, in: view) }
  }

  static func dismantleNSView(_ view: WKWebView, coordinator: Coordinator) {
    coordinator.pending?.cancel()
    view.stopLoading()
    view.navigationDelegate = nil
  }

  final class Coordinator: NSObject, WKNavigationDelegate {
    private static let rules = """
    [{"trigger":{"url-filter":"^https?:"},"action":{"type":"block"}},
     {"trigger":{"url-filter":"^wss?:"},"action":{"type":"block"}},
     {"trigger":{"url-filter":"^file:"},"action":{"type":"block"}},
     {"trigger":{"url-filter":"^ftp:"},"action":{"type":"block"}}]
    """
    var problem: Binding<String?>
    var pending: Task<Void, Never>?
    private(set) var html = ""
    private var installedRules = false

    init(problem: Binding<String?>) { self.problem = problem }

    func load(_ html: String, in view: WKWebView) {
      self.html = html
      pending?.cancel()
      pending = Task { @MainActor [weak self, weak view] in
        do {
          guard let self, let view else { return }
          if !self.installedRules {
            guard let rules = try await WKContentRuleListStore.default().compileContentRuleList(
              forIdentifier: "DunlinOfflineHTMLAnimation", encodedContentRuleList: Self.rules)
            else { self.problem.wrappedValue = appText("chat_htmlanimation.animated_isolation_created_780276c9e"); return }
            guard !Task.isCancelled else { return }
            view.configuration.userContentController.add(rules)
            self.installedRules = true
          }
          guard !Task.isCancelled else { return }
          view.loadHTMLString(html, baseURL: nil)
        } catch {
          if !Task.isCancelled { self?.problem.wrappedValue = appText("chat_htmlanimation.animated_isolation_created_780276c9e") }
        }
      }
    }

    func webView(_ webView: WKWebView, decidePolicyFor action: WKNavigationAction,
      decisionHandler: @escaping (WKNavigationActionPolicy) -> Void) {
      let url = action.request.url?.absoluteString
      let main = action.targetFrame?.isMainFrame
      let document = (url == "about:blank" && main == true) || (url == "about:srcdoc" && main == false)
      decisionHandler(action.navigationType == .other && document ? .allow : .cancel)
    }

    func webViewWebContentProcessDidTerminate(_ webView: WKWebView) {
      problem.wrappedValue = appText("chat_htmlanimation.animation_stopped_f9f69a386")
    }
  }
}
