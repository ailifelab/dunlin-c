// Diagnostic native drag host; no passing release gesture claim without an ended session and observed destination effect.
import SwiftUI
import AppKit
final class OwnedFileDragView:NSView,NSDraggingSource {
 var count=0
 private var gestureStarted=false
 override func mouseDown(with event:NSEvent){gestureStarted=false}
 override init(frame:NSRect){super.init(frame:frame);setAccessibilityElement(true);setAccessibilityRole(.button);setAccessibilityLabel("Owned file drag source")}
 required init?(coder:NSCoder){fatalError("fixture only")}
 override func acceptsFirstMouse(for event:NSEvent?)->Bool{true}
 override var intrinsicContentSize:NSSize {NSSize(width:140,height:110)}
 override func draw(_ dirtyRect:NSRect){
  NSColor.controlBackgroundColor.setFill();bounds.fill()
  ("Drag two\nowned files \(count)" as NSString).draw(in:bounds.insetBy(dx:12,dy:20),withAttributes:[.font:NSFont.systemFont(ofSize:16),.foregroundColor:NSColor.labelColor])
 }
 override func mouseDragged(with event:NSEvent){
  guard !gestureStarted else{return};gestureStarted=true
  count += 1;setAccessibilityValue("started \(count)");needsDisplay=true
  guard let path=Bundle.main.object(forInfoDictionaryKey:"DunlinDragFixtureFiles") as? String else{return}
  let items=["alpha.txt","beta.txt"].enumerated().map {index,name in
   let item=NSDraggingItem(pasteboardWriter:URL(fileURLWithPath:path).appendingPathComponent(name) as NSURL)
   item.setDraggingFrame(NSRect(x:12,y:20+index*24,width:100,height:22),contents:NSImage(systemSymbolName:"doc",accessibilityDescription:name));return item
  }
  beginDraggingSession(with:items,event:event,source:self)
 }
 func draggingSession(_ session:NSDraggingSession,sourceOperationMaskFor context:NSDraggingContext)->NSDragOperation{.copy}
 func draggingSession(_ session:NSDraggingSession,endedAt point:NSPoint,operation:NSDragOperation){
  guard let window,let content=window.contentView else{return}
  let local=content.convert(window.convertPoint(fromScreen:point),from:nil)
  let target=content.hitTest(local).map{String(describing:type(of:$0))} ?? "none"
  setAccessibilityValue("ended op=\(operation.rawValue) local=\(Int(local.x)),\(Int(local.y)) target=\(target)")
 }
}
struct OwnedFileDragSource:NSViewRepresentable {
 func makeNSView(context:Context)->OwnedFileDragView {OwnedFileDragView()}
 func updateNSView(_ view:OwnedFileDragView,context:Context){}
}
@main struct NativeDragFixture:App {
 @StateObject var store=WorkspaceStore()
 var body:some Scene {
  WindowGroup {HStack(spacing:0){VStack{Text("Owned drag fixture").font(.caption);OwnedFileDragSource().frame(width:140,height:110);Spacer()}.frame(width:150);MainView().environmentObject(store)}}.defaultSize(width:1440,height:850)
 }
}
