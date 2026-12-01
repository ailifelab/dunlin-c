// Review-artifact renderer only. This is not Dunlin application implementation.
import AppKit
import WebKit
let args=CommandLine.arguments
let source=URL(fileURLWithPath:args[1],isDirectory:true)
let target=URL(fileURLWithPath:args[2],isDirectory:true)
let files=(try! FileManager.default.contentsOfDirectory(at:source,includingPropertiesForKeys:nil)).filter{$0.pathExtension=="svg"}.sorted{$0.lastPathComponent<$1.lastPathComponent}
let app=NSApplication.shared
app.setActivationPolicy(.prohibited)
class Renderer:NSObject,WKNavigationDelegate{
 let web=WKWebView(frame:NSRect(x:0,y:0,width:1440,height:1000))
 var index=0
 override init(){super.init();web.navigationDelegate=self}
 func next(){if index>=files.count {NSApplication.shared.terminate(nil);return};web.loadFileURL(files[index],allowingReadAccessTo:source)}
 func webView(_ webView:WKWebView,didFinish navigation:WKNavigation!){
  DispatchQueue.main.asyncAfter(deadline:.now()+0.15){
   self.web.evaluateJavaScript("JSON.stringify(Array.from(document.querySelectorAll('text')).map(t=>{let b=t.getBBox();return {text:t.textContent,x:b.x,y:b.y,w:b.width,h:b.height}}).filter(b=>b.x < 0 || b.y < 0 || b.x+b.w > 1440 || b.y+b.h > 1000))") { result,error in
    if let value=result as? String, value != "[]" {print("BOUNDARY",files[self.index].lastPathComponent,value)}
   }
   let c=WKSnapshotConfiguration();c.rect=NSRect(x:0,y:0,width:1440,height:1000);c.snapshotWidth=1440
   self.web.takeSnapshot(with:c){img,err in
    guard let img=img,let tiff=img.tiffRepresentation,let bitmap=NSBitmapImageRep(data:tiff),let png=bitmap.representation(using:.png,properties:[:]) else{print("ERROR",files[self.index].lastPathComponent,String(describing:err));exit(1)}
    try! png.write(to:target.appendingPathComponent(files[self.index].lastPathComponent+".png"));print(files[self.index].lastPathComponent);self.index+=1;self.next()
   }
  }
 }
 func webView(_ webView:WKWebView,didFail navigation:WKNavigation!,withError error:Error){print(error);exit(2)}
}
let renderer=Renderer();renderer.next();app.run()
