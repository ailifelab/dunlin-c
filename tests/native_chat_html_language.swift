import AppKit
import SwiftUI
import WebKit

@MainActor
private final class AnimationLanguageProbe: NSObject, WKScriptMessageHandler {
  private(set) var language: String?

  func userContentController(_ controller: WKUserContentController, didReceive message: WKScriptMessage) {
    if !message.frameInfo.isMainFrame { language = message.body as? String }
  }

  func install(on webView: WKWebView) {
    let controller = webView.configuration.userContentController
    controller.add(self, contentWorld: .defaultClient, name: "observedAnimationLanguage")
    controller.addUserScript(WKUserScript(source: """
      if (window !== window.parent) {
        const marker = document.getElementById('language');
        window.webkit.messageHandlers.observedAnimationLanguage.postMessage(marker.textContent);
      }
      """, injectionTime: .atDocumentEnd, forMainFrameOnly: false, in: .defaultClient))
  }
}

@main
private struct NativeAnimationLanguageChecks {
  @MainActor static func main() async {
    NSApplication.shared.setActivationPolicy(.prohibited)
    let fixture = """
      <!doctype html><html lang="zh-Hant-TW"><head></head><body>
      <canvas width="16" height="16"></canvas><p id="language"></p>
      <script>
        document.getElementById('language').textContent = document.documentElement.lang;
        requestAnimationFrame(() => {});
      </script></body></html>
      """
    guard let animation = ChatHTMLAnimation(fixture) else {
      fatalError("complete animation with language metadata was rejected")
    }
    let host = NSHostingView(rootView:
      ChatHTMLAnimationPlayer(html: animation.playerDocument, problem: .constant(nil)))
    let window = NSWindow(contentRect: NSRect(x: 0, y: 0, width: 420, height: 380),
      styleMask: .borderless, backing: .buffered, defer: false)
    window.contentView = host
    host.layoutSubtreeIfNeeded()
    guard let webView = webView(in: host) else { fatalError("native animation player did not mount") }
    let probe = AnimationLanguageProbe()
    probe.install(on: webView)
    let deadline = Date().addingTimeInterval(10)
    while probe.language == nil && Date() < deadline {
      try? await Task.sleep(for: .milliseconds(25))
    }
    precondition(probe.language == "zh-Hant-TW", "did not observe the expected language in the native iframe")
    precondition(!webView.configuration.websiteDataStore.isPersistent)
    print("PASS offscreen production WKWebView player ran local HTML in the iframe with lang=zh-Hant-TW")
    window.contentView = nil
    window.close()
  }

  @MainActor private static func webView(in view: NSView) -> WKWebView? {
    if let webView = view as? WKWebView { return webView }
    return view.subviews.lazy.compactMap { webView(in: $0) }.first
  }
}
