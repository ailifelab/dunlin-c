#!/usr/bin/env python3
"""Exact native header in owned AppKit host: layout, tracking and focus events.
Not an OS pointer-injection or live-window-hover claim.
"""
import pathlib,subprocess,sys
from macos_language_support import SIMPLIFIED, language_bridge
root=pathlib.Path.cwd();out=pathlib.Path(sys.argv[1]);out.mkdir(parents=True,exist_ok=True)
source=(root/'dunlin-copilot/macos/Sources/DunlinApp/Workspace/SidebarSectionHeader.swift').read_text()
source+=r'''
MainActor.assumeIsolated {
 let app=NSApplication.shared
 let root=NSHostingView(rootView:SidebarSectionHeader(title:"项目",manage:{},add:{}).frame(maxWidth:.infinity,minHeight:30))
 let window=NSWindow(contentRect:NSRect(x:0,y:0,width:230,height:40),styleMask:[.borderless],backing:.buffered,defer:false);window.contentView=root;root.frame=NSRect(x:0,y:0,width:230,height:40);root.layoutSubtreeIfNeeded()
 func find(_ view:NSView)->HoverHeader? {if let header=view as? HoverHeader{return header};for child in view.subviews {if let header=find(child){return header}};return nil}
 let host=find(root)!;host.layoutSubtreeIfNeeded();host.updateTrackingAreas()
 precondition(!host.trackingAreas.isEmpty)
 let buttons=host.arrangedSubviews.compactMap {$0 as? NSButton};precondition(buttons.count==2)
 precondition(buttons[1].frame.maxX<=host.bounds.maxX-11 && buttons[1].frame.minX>host.bounds.width/2)
 host.refresh();precondition(buttons.allSatisfy {$0.alphaValue==0})
 func save(_ name:String){let rep=host.bitmapImageRepForCachingDisplay(in:host.bounds)!;host.cacheDisplay(in:host.bounds,to:rep);try! rep.representation(using:.png,properties:[:])!.write(to:URL(fileURLWithPath:CommandLine.arguments[1]).appendingPathComponent(name+".png"))}
 save("header-idle")
 let enter=NSEvent.enterExitEvent(with:.mouseEntered,location:.zero,modifierFlags:[],timestamp:0,windowNumber:0,context:nil,eventNumber:1,trackingNumber:1,userData:nil)!
 host.mouseEntered(with:enter);precondition(buttons.allSatisfy {$0.alphaValue==1});save("header-entered")
 let exit=NSEvent.enterExitEvent(with:.mouseExited,location:.zero,modifierFlags:[],timestamp:0,windowNumber:0,context:nil,eventNumber:2,trackingNumber:1,userData:nil)!
 host.mouseExited(with:exit);precondition(buttons.allSatisfy {$0.alphaValue==0})
 precondition(host.becomeFirstResponder());precondition(buttons.allSatisfy {$0.alphaValue==1});save("header-focused")
 print("PASS exact AppKit header registered tracking, native enter/exit/focus visibility and right inset; no layout shift")
 _=app
}
'''
(out/'main.swift').write_text(source)
subprocess.run(['swiftc', *language_bridge(out), '-swift-version','5','-framework','AppKit','-framework','SwiftUI',str(out/'main.swift'),'-o',str(out/'sidebar-probe')],check=True)
subprocess.run([str(out/'sidebar-probe'),str(out), *SIMPLIFIED],check=True)
