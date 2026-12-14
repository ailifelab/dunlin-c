import Foundation

@main struct HTMLChecks {
  static func main() {
    let exact = "let x = \"<&>\"\r\n  保留缩进\r\n"
    let source = "# 清楚的回复\n\n**重点** 与 `code`\n\n- 第一项\n- 第二项\n\n| 项目 | 结果 |\n| --- | --- |\n| 文件 | 已完成 |\n\n> 引用原文\n\n```swift\r\n" + exact + "```\r\n"
    let doc = ChatHTMLDocument(source, dark: false, fontSize: 16)
    precondition(doc.code == [exact])
    for value in ["<h1>清楚的回复</h1>", "<strong>重点</strong>", "<code>code</code>",
      "<table>", "<th>项目</th>", "<td>已完成</td>", "<blockquote>", "class='list-item'",
      "href='dunlin-copy:\(doc.sourceID)/0'", "&lt;&amp;&gt;"] { precondition(doc.html.contains(value), value) }
    let localURL = "http://127.0.0.1:8787/"
    let boldURL = ChatHTMLDocument("刷新 **\(localURL)**（建议 `Cmd + Shift + R` 强刷一次）", dark: false, fontSize: 16)
    let previouslyLinked = ChatHTMLDocument(
      #"刷新 **[http://127.0.0.1:8787/\*\*（建议](http://127.0.0.1:8787/**（建议) `Cmd + Shift + R` 强刷一次）"#,
      dark: false, fontSize: 16)
    for result in [boldURL, previouslyLinked] {
      precondition(result.html.contains("href='\(localURL)'") && result.html.contains("<strong>\(localURL)</strong>"))
      precondition(result.html.contains("（建议 <code>Cmd + Shift + R</code> 强刷一次）"))
    }
    let bareURL = ChatHTMLDocument("刷新 \(localURL)，再继续。", dark: false, fontSize: 16)
    precondition(bareURL.html.contains("href='\(localURL)'") && bareURL.html.contains("</a>，再继续。"))
    let literalURL = ChatHTMLDocument("`**\(localURL)**（建议）` [example](https://example.com/a_(b))",
      dark: false, fontSize: 16)
    precondition(literalURL.html.contains("<code>**\(localURL)**（建议）</code>"))
    precondition(literalURL.html.contains("href='https://example.com/a_(b)'"))
    let hostile = "[x](javascript:alert(1)) [local](file:///private/fixture) [web](https://example.com/test)\n\n<script>alert('x')</script><img src='http://127.0.0.1:1/pixel'><iframe src='file:///private/fixture'></iframe>"
    let safe = ChatHTMLDocument(hostile, dark: true, fontSize: .infinity).html
    precondition(!safe.contains("<script>") && !safe.contains("<img ") && !safe.contains("<iframe "))
    precondition(!safe.contains("href='javascript:") && !safe.contains("href='file:"))
    precondition(safe.contains("href='https://example.com/test'"))
    precondition(safe.contains("script-src 'none'") && safe.contains("connect-src 'none'") && safe.contains("img-src data:;"))
    precondition(safe.contains("color-scheme:dark") && safe.contains("font-size:14.0px") && safe.contains("line-height:1.5"))
    for bad in ["javascript:alert(1)","file:///tmp/x","data:text/html,abc","dunlin-copy:0","https://user:secret@example.com","https:///", "mailto:a@example.com"] {
      precondition(ChatHTMLDocument.externalLink(bad) == nil, bad)
    }
    precondition(ChatHTMLDocument.externalLink("https://example.com/a?q=x") != nil)
    precondition(ChatHTMLDocument("```\nunfinished", dark: false, fontSize: 10).code == ["unfinished"])
    precondition(ChatHTMLDocument("", dark: false, fontSize: 16).code.isEmpty)
    let themed=ChatHTMLDocument(source,dark:false,fontSize:16,palette:["text":"#123ABC","secondary":"#456789","accent":"#00aaff","surface":"#182D3D"])
    precondition(themed.html.contains("--text:#123ABC;--muted:#456789") && themed.html.contains("--link:#00aaff"))
    precondition(themed.sourceID==doc.sourceID && themed.code==doc.code)
    let injected=ChatHTMLDocument(source,dark:false,fontSize:16,palette:["text":"#123456;}</style><script>evil</script>","accent":"#12zzzz"])
    precondition(!injected.html.contains("<script>evil") && injected.html.contains("--text:#202328") && injected.html.contains("--link:#1769c2"))
    let svg = "<svg xmlns='http://www.w3.org/2000/svg' viewBox='0 0 20 20'>\n<circle cx='10' cy='10' r='9'/>\n</svg>\n"
    for reply in [svg, "```svg\n" + svg + "```", "图片如下\n\n```image/svg+xml\n" + svg + "```"] {
      let preview = ChatHTMLDocument(reply, dark: false, fontSize: 16)
      precondition(preview.html.contains("<img alt='SVG 矢量图预览' src='data:image/svg+xml;base64,"))
      precondition(preview.code == [svg] && preview.html.contains("复制源码"))
    }
    let svgWithoutNS = "<svg viewBox='0 0 20 20'><circle cx='10' cy='10' r='9'/></svg>"
    precondition(ChatHTMLDocument(svgWithoutNS, dark: false, fontSize: 16).html.contains("data:image/svg+xml;base64,"))
    for bad in [
      "<script>alert(1)</script>", "<foreignObject />", "<image href='https://example.com/x'/>",
      "<a href='file:///private/x'/>", "<circle onload='alert(1)'/>",
      "<circle fill='&#117;rl(https://example.com/x)'/>", "<circle style='fill:red'/>",
      "<g xmlns='https://example.com' />", "<!DOCTYPE x [<!ENTITY y SYSTEM 'file:///private/x'>]>",
      String(repeating: "<g/>", count: 601), String(repeating: " ", count: 100_000),
    ] {
      let source = "<svg>" + bad + "</svg>"
      let fallback = ChatHTMLDocument(source, dark: false, fontSize: 16)
      precondition(!fallback.html.contains("<img ") && fallback.code == [source])
      precondition(fallback.html.contains("此 SVG 仅显示源码"))
    }
    let local = "<svg><defs><linearGradient id='color'><stop offset='0' stop-color='red'/></linearGradient></defs><circle fill='url(#color)'/></svg>"
    precondition(ChatHTMLDocument(local, dark: false, fontSize: 16).html.contains("data:image/svg+xml;base64,"))
    let unfinished = ChatHTMLDocument("```svg\n" + svg, dark: false, fontSize: 16)
    precondition(!unfinished.html.contains("<img ") && unfinished.html.contains("生成中") && unfinished.code == [svg])
    let formats = ChatHTMLDocument("```csv\na,b\n```\n```json\n{}\n```\n```html\n<button>unsafe</button>\n```", dark: false, fontSize: 16)
    for label in ["CSV 表格", "JSON 文档", "HTML 源码", "&lt;button&gt;"] { precondition(formats.html.contains(label)) }
    let result = "已读取八个文件。\n\n```json\r\n{\"min\":35}\r\n```\n\n没有待补的计算。"
    let split = ChatTaskJSON(result)!
    let summary = ChatHTMLDocument(result, dark: false, fontSize: 16, blocks: split.summary)
    let details = ChatHTMLDocument(result, dark: false, fontSize: 16, blocks: split.details)
    precondition(summary.html.contains("没有待补的计算。") && !summary.html.contains("JSON 文档"))
    precondition(details.html.contains("JSON 文档") && details.code == ["{\"min\":35}\r\n"])
    precondition(ChatTaskJSON("{\"a\":[1,2]}")?.summary == [])
    precondition(ChatTaskJSON("```json\n{unfinished") == nil)
    precondition(ChatTaskJSON(svg) == nil)
    checkAnimationLanguage()
    print("PASS completed task JSON splits from prose without changing original source; SVG rendering remains independent")
    print("PASS raw and fenced SVG previews, exact source, unsafe/incomplete fallback and explicit document format labels")
    print("PASS strict third-party color projection, rejected CSS injection and preserved source/code identity")
    print("PASS HTML layout contract: CJK headings/lists/tables/emphasis, exact CRLF code copy source, escaping, CSP and explicit external link policy")
  }

  static func checkAnimationLanguage() {
    let body = "<head></head><body><canvas></canvas><script>requestAnimationFrame(() => {});</script></body></html>"
    func document(_ attributes: String) -> String {
      " \r\n<!doctype html><html\(attributes)>\(body)\r\n"
    }
    let plain = document("")
    precondition(ChatHTMLAnimation(plain)?.source.utf8.elementsEqual(plain.utf8) == true)
    for (attributes, language) in [
      (" lang=\"en\"", "en"), (" LANG = 'zh-Hant-TW' ", "zh-Hant-TW"),
      (" lang=es-419", "es-419"), (" lang=\"\"", ""),
    ] {
      let html = document(attributes)
      for reply in [html, "```html\r\n" + html + "```\r\n"] {
        guard let animation = ChatHTMLAnimation(reply) else {
          preconditionFailure("complete animation with \(attributes) was rejected")
        }
        precondition(animation.source.utf8.elementsEqual(html.utf8))
        precondition(animation.playerDocument.contains("&lt;html lang=&#39;\(language)&#39;&gt;"))
        precondition(animation.playerDocument.contains("sandbox=\"allow-scripts\""))
      }
    }
    let invalidLanguage = document(" lang='en--US'")
    let longLanguage = document(" lang='" + Array(repeating: "abcdefgh", count: 8).joined(separator: "-") + "'")
    let html = document(" lang='en'")
    let atLimit = String(repeating: " ", count: 64 * 1024 - html.utf8.count) + html
    precondition(ChatHTMLAnimation(atLimit)?.source.utf8.elementsEqual(atLimit.utf8) == true)
    let staticHTML = "<html lang='en'><head></head><body><p>Static</p></body></html>"
    for reply in [
      invalidLanguage, longLanguage, staticHTML, "```html\r\n" + html, "Before\n\n```html\n" + html + "```",
      html.replacingOccurrences(of: "</html>", with: ""), " " + atLimit,
      document(" dir='ltr'"),
    ] {
      precondition(ChatHTMLAnimation(reply) == nil)
    }
    print("PASS bounded HTML language metadata, raw and fenced exact source, and playback admission controls")
  }
}
