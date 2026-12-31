import AppKit
import SwiftUI
import WebKit
@testable import Dunlin_Copilot

@MainActor private final class HeightLog: ObservableObject {
  @Published var height:CGFloat=48
  var writes:[CGFloat]=[]
}

private struct MeasuredReply:View {
  @ObservedObject var log:HeightLog
  let document:ChatHTMLDocument
  var body:some View {
    ChatHTMLView(document:document,height:Binding(get:{log.height},set:{
      log.writes.append($0)
      log.height=$0
    })).frame(height:log.height)
  }
}

@MainActor private final class Lifetime {
  weak var web:WKWebView?
  weak var coordinator:ChatHTMLView.Coordinator?
  weak var log:HeightLog?
}

extension Host {
  static func stress(_ window:NSWindow) async throws {
    for iteration in 1...3 {
      let weakLinks=Lifetime()
      try await exercise(window,iteration,weakLinks)
      try await wait("release \(iteration)") {
        weakLinks.web==nil && weakLinks.coordinator==nil && weakLinks.log==nil
      }
      print("RELEASE",iteration,"web=nil coordinator=nil binding-owner=nil")
    }
  }

  private static func exercise(_ window:NSWindow,_ iteration:Int,_ weakLinks:Lifetime) async throws {
    let log=HeightLog()
    let long="正文 \(iteration)\n\n"+String(repeating:"多段内容折行与字号变化 12345 中文排版。 ",count:42)
    func make(_ text:String)->AnyView {
      AnyView(MeasuredReply(log:log,document:ChatHTMLDocument(text,dark:false,fontSize:16)))
    }
    let host=NSHostingView(rootView:make(long))
    window.setContentSize(NSSize(width:780,height:1800))
    window.contentView=host
    host.layoutSubtreeIfNeeded()
    try await wait("mount"){find(host,WKWebView.self) != nil}
    guard let web=find(host,WKWebView.self),let coordinator=web.navigationDelegate as? ChatHTMLView.Coordinator else {
      throw Failure(message:"missing coordinator")
    }
    weakLinks.web=web; weakLinks.coordinator=coordinator; weakLinks.log=log
    func width(_ value:Int) {
      window.setContentSize(NSSize(width:value,height:1800))
      host.layoutSubtreeIfNeeded()
    }
    func verify(_ label:String,_ expectedWidth:Int,_ prefix:String) async throws {
      try await wait("page"){!web.isLoading && web.url?.absoluteString=="about:blank"}
      try await Task.sleep(for:.milliseconds(550))
      host.layoutSubtreeIfNeeded()
      let value=try await inspect(web,"[innerWidth, document.querySelector('article').offsetHeight, document.querySelector('article').innerText]")
      guard let data=value as? [Any],let w=data[0] as? NSNumber,let h=data[1] as? NSNumber,let text=data[2] as? String else {
        throw Failure(message:"DOM result")
      }
      let expected=max(24,CGFloat(h.doubleValue))
      print("VERIFY",iteration,label,"width",w,"DOM",h,"frame",web.frame,"binding",log.height,"head",text.prefix(8))
      try check(w.intValue==expectedWidth && text.hasPrefix(prefix) && abs(log.height-expected)<=2 &&
        abs(web.frame.height-expected)<=2 && find(host,WKWebView.self)===web,"document / width / view / height")
    }
    try await verify("start",780,"正文")
    for w in [370,780,368,369,780,370] {
      width(w)
      try await verify("step",w,"正文")
    }
    // 只在独立宿主的隔离内容世界计数，返回 WebKit 原本的矩形，不修改正文和度量。
    let installed=try await inspect(web,"""
    (()=>{const a=document.querySelector('article'),rect=a.getBoundingClientRect.bind(a);
          globalThis.reads=0;a.getBoundingClientRect=()=>{globalThis.reads++;return rect()};return true})()
    """)
    try check(installed as? Bool==true,"local measurement counter")
    // 同一主线程批量变宽，故意在未返回时重复请求；最终宽度回到原值。
    for _ in 0..<100 { coordinator.measure() }
    for i in 0..<60 { width(i%2==0 ? 780:370) }
    try await verify("burst",370,"正文")
    let count=try await inspect(web,"globalThis.reads") as? NSNumber
    try await Task.sleep(for:.milliseconds(620))
    let idle=try await inspect(web,"globalThis.reads") as? NSNumber
    print("BOUNDED",iteration,"100 requests, 60 widths, reads",count ?? -1,"after idle",idle ?? -1)
    try check((1...5).contains(count?.intValue ?? 0) && idle==count,"bounded, no idle polling")
    let final="最终短句 \(iteration)"
    for i in 0..<12 {
      host.rootView=make("过渡 \(i)\n\n"+long)
      width(i%2==0 ? 640:380)
      try await Task.sleep(for:.milliseconds(9))
    }
    host.rootView=make(final)
    width(460)
    try await verify("final",460,final)
    let last=log.writes.count
    try await Task.sleep(for:.milliseconds(400))
    try check(log.writes.count==last && log.height==24,"no late stale writes")
    // 在已有异步测量、下一次宽度复测待发时移除，持有本地引用以检查拆卸后的委托和回调。
    for _ in 0..<10 { coordinator.measure() }
    width(510)
    host.rootView=AnyView(EmptyView())
    host.layoutSubtreeIfNeeded()
    try await wait("dismantle"){coordinator.webView==nil && web.navigationDelegate==nil}
    let writes=log.writes.count
    web.setFrameSize(NSSize(width:310,height:24))
    try await Task.sleep(for:.milliseconds(450))
    try check(log.writes.count==writes,"no writes after detach")
    window.contentView=nil
  }
}
