import AppKit
import SwiftUI

@MainActor func renderPanel(_ store: WorkspaceStore) -> Object {
  let app = NSApplication.shared
  app.setActivationPolicy(.prohibited)
  let window = NSWindow(contentRect: NSRect(x:-30000,y:-30000,width:880,height:760),
                        styleMask:[.borderless],backing:.buffered,defer:false)
  window.isReleasedWhenClosed = false
  window.isExcludedFromWindowsMenu = true
  window.ignoresMouseEvents = true
  let view = NSHostingView(rootView:SettingsCommandEnvironment().environmentObject(store))
  let initial = store.queue.submitted
  window.contentView = view
  // 激活 SwiftUI 的任务生命周期，但窗口保持透明、离屏、非主窗口且不接收鼠标事件。
  window.alphaValue = 0
  window.setFrameOrigin(NSPoint(x:-30000,y:-30000))
  window.orderBack(nil)
  window.contentView?.layoutSubtreeIfNeeded()
  defer { window.orderOut(nil); window.contentView = nil; window.close() }
  func settle() {
    RunLoop.main.run(until:Date().addingTimeInterval(0.45))
    store.queue.sync {}
    RunLoop.main.run(until:Date().addingTimeInterval(0.30))
    view.layoutSubtreeIfNeeded()
  }
  settle()
  let first = store.queue.submitted
  // 由本机首次离屏渲染测得按钮中心。只投递给本窗口，不合成跨应用事件。
  let fromTop: CGFloat = store.inboundMCP == nil ? 170 : 132
  let point = NSPoint(x:52, y:view.isFlipped ? fromTop : view.bounds.height-fromTop)
  let local = view.convert(point,to:nil)
  func event(_ kind: NSEvent.EventType) -> NSEvent {
    NSEvent.mouseEvent(with:kind,location:local,modifierFlags:[],timestamp:ProcessInfo.processInfo.systemUptime,
                       windowNumber:window.windowNumber,context:nil,eventNumber:1,clickCount:1,pressure:1)!
  }
  app.postEvent(event(.leftMouseUp), atStart:true)
  window.sendEvent(event(.leftMouseDown))
  if let up = app.nextEvent(matching:.leftMouseUp, until:Date(), inMode:.default,dequeue:true),
     up.window === window { window.sendEvent(up) }
  settle()
  let last = store.queue.submitted
  let image = view.bitmapImageRepForCachingDisplay(in:view.bounds)!
  view.cacheDisplay(in:view.bounds,to:image)
  let url = URL(fileURLWithPath:FileManager.default.currentDirectoryPath)
    .appendingPathComponent("panel-\(getpid()).png")
  try! image.representation(using:.png,properties:[:])!.write(to:url,options:.withoutOverwriting)
  precondition(!window.isKeyWindow && !window.isMainWindow && window.alphaValue == 0)
  window.orderOut(nil)
  return ["first": first-initial, "refresh":last-first, "visible":window.isVisible,
          "width":view.fittingSize.width, "height":view.bounds.height, "panel":url.lastPathComponent]
}
