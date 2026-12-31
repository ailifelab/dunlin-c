import AppKit
import SwiftUI
import WebKit
@testable import Dunlin_Copilot

extension Host {
  static func inspect(_ web:WKWebView,_ expr:String) async throws -> Any {
    try await withCheckedThrowingContinuation { continuation in
      web.evaluateJavaScript(expr,in:nil,in:.defaultClient) { continuation.resume(with:$0) }
    }
  }

  static func rich(_ win:NSWindow) async throws {
    let body=String(repeating:"海港笔记与中文换行测试，双语排版。Swift on macOS. ",count:14)
    let source="""
    # 离屏排版

    **粗体** 与 `inline` 以及原样字符 <label>。

    | 资料 | 状态 |
    | --- | --- |
    | 中文 | 完成 |

    ```swift
    let x = "合成文本"
    ```

    \(body)

    尾行锚点
    """
    try source.write(toFile:"source.md",atomically:true,encoding:.utf8)
    func content(_ value:String,dark:Bool=false,size:CGFloat=16) -> AnyView {
      AnyView(ChatHTMLContent(source:value).environment(\.chatBodySize,size).environment(\.colorScheme,dark ? .dark:.light))
    }
    let host=NSHostingView(rootView:content(source))
    win.setContentSize(NSSize(width:780,height:1700))
    win.contentView=host
    host.layoutSubtreeIfNeeded()
    try await wait("WKWebView"){ find(host,WKWebView.self) != nil }
    let web=find(host,WKWebView.self)!
    try await wait("about blank"){!web.isLoading && web.url?.absoluteString=="about:blank"}
    print("WEB",NSStringFromClass(type(of:web)),web.accessibilityLabel() ?? "")
    try check(!web.configuration.websiteDataStore.isPersistent && !web.configuration.defaultWebpagePreferences.allowsContentJavaScript && web.navigationDelegate != nil,"ephemeral store and disabled page JS")
    var failed:[String]=[]
    func measure(_ label:String) async throws -> CGFloat {
      try await settle(host)
      let raw=try await inspect(web,"""
      (()=>{const a=document.querySelector('article'), r=a.getBoundingClientRect();
        return [r.width,r.height,document.documentElement.scrollWidth,innerWidth,
          document.querySelectorAll('script,img,iframe,object,embed,label').length,
          parseFloat(getComputedStyle(document.body).fontSize),
          parseFloat(getComputedStyle(document.body).lineHeight),
          a.lastElementChild.getBoundingClientRect().bottom-r.top]})()
      """)
      guard let data=raw as? [NSNumber],data.count==8 else { throw Failure(message:"DOM metrics") }
      let size=data.map{CGFloat($0.doubleValue)}
      print("DOM",label,size,"frame",web.frame)
      try check(size[0]>0 && size[1]>0 && size[2]<=size[3]+1 && size[4]==0 && size[7]<=size[1]+1,"no extra resource or overflow")
      // 追踪滚动条出现、消失前后正文高度与绑定值。失败留到末尾统一退出，以便保留后续主题及换文证据。
      let deadline=Date().addingTimeInterval(10)
      var samples=0
      while true {
        host.layoutSubtreeIfNeeded()
        let current=try await inspect(web,"[document.querySelector('article').getBoundingClientRect().height,document.documentElement.clientWidth,innerWidth,innerHeight,document.documentElement.scrollHeight]")
        guard let dims=current as? [NSNumber] else { throw Failure(message:"metrics") }
        let actual=CGFloat(dims[0].doubleValue)
        let binding=(web.navigationDelegate as? ChatHTMLView.Coordinator)?.height.wrappedValue ?? -1
        if samples<4 || samples%10==0 {print("SAMPLE",label,samples,dims.map{$0.doubleValue},"frame",web.frame.height,"binding",binding)}
        if abs(web.frame.height-max(24,ceil(size[1])))<=2 && abs(web.frame.height-max(24,ceil(actual)))<=2 && samples>=4 {break}
        if Date()>deadline {
          print("FAIL auto height",label,"initial",size[1],"latest",actual,"binding",binding,"frame",web.frame.height)
          failed.append(label); break
        }
        samples+=1
        try await Task.sleep(for:.milliseconds(125))
      }
      try check(abs(web.frame.width-size[0])<=2 && size[6]==size[5]*1.5,"native width and font leading")
      return size[1]
    }
    func capture(_ label:String) async throws {
      let config=WKSnapshotConfiguration()
      config.afterScreenUpdates=false
      var finished=false
      var photo:NSImage?
      web.takeSnapshot(with:config) { image,error in
        if let error { print("SNAPSHOT",error) }
        photo=image
        finished=true
      }
      try await wait("snapshot"){finished}
      guard let data=photo?.tiffRepresentation,let bitmap=NSBitmapImageRep(data:data) else { throw Failure(message:"snapshot image") }
      try png(bitmap,label)
    }
    let wide=try await measure("wide")
    let semantics=try await inspect(web,"""
    [document.querySelector("h1")?.innerText, document.querySelector("strong")?.innerText,
     document.querySelector("tbody td")?.innerText, document.querySelector("pre code")?.innerText.trim(),
     document.querySelector("article")?.lastElementChild.innerText]
    """)
    print("MARKUP",semantics)
    try check(semantics as? [String]==["离屏排版","粗体","中文","let x = \"合成文本\"","尾行锚点"],"rich structure and end marker")
    try await capture("wide")
    win.setContentSize(NSSize(width:370,height:1700))
    try await wait("narrow"){host.layoutSubtreeIfNeeded();return web.frame.width<400}
    let narrow=try await measure("narrow")
    try check(narrow>wide,"real reflow")
    try await capture("narrow")
    if failed.contains("narrow"),let coordinator=web.navigationDelegate as? ChatHTMLView.Coordinator {
      // 已记录自动布局失败。独立调用生产测量函数确认换行完成后的高度，不改变失败结论。
      coordinator.measure()
      try await Task.sleep(for:.milliseconds(400))
      host.layoutSubtreeIfNeeded()
      let current=try await inspect(web,"document.querySelector('article').getBoundingClientRect().height")
      print("CONTROL after explicit measure",current,"frame",web.frame.height,"binding",coordinator.height.wrappedValue)
      try await capture("control")
    }
    host.rootView=content(source,dark:true,size:20)
    try await Task.sleep(for:.milliseconds(550))
    let large=try await measure("large")
    let theme=try await inspect(web,"getComputedStyle(document.documentElement).colorScheme")
    try check(large>narrow && (theme as? String)=="dark","dark large text")
    try await capture("large")
    host.rootView=content("# 临时回复\n\n"+body)
    host.rootView=content("最后的 **完成**。")
    try await Task.sleep(for:.milliseconds(550))
    let final=try await measure("replacement")
    let result=try await inspect(web,"document.querySelector('article').innerText")
    try check(final<wide && result as? String=="最后的 完成。","replacement text and height")
    try check(failed.isEmpty,"auto heights within two points, failures=\(failed)")
  }
}
