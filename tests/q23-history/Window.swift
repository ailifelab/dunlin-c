import SwiftUI
import AppKit
import CryptoKit
@testable import Dunlin_Copilot

extension Trial {
    func ui(_ request: Fields) throws -> Fields {
        if request["op"] as? String == "refresh" {
            guard let window else { throw Refused("no window") }
            store.busy = request["busy"] as? Bool == true
            pump(store.busy ? 1.85 : 0.45)
            return try snapshot(window, request)
        }
        guard request["op"] as? String == "window" else { throw Refused("command") }
        let app = NSApplication.shared
        if app.activationPolicy() != .prohibited { _ = app.setActivationPolicy(.prohibited) }
        guard app.activationPolicy() == .prohibited && !app.isActive else { throw Refused("activation") }
        let target: AnyView
        switch request["page"] as? String {
        case "tools": target = AnyView(ToolRecordsView(initialChat: chat))
        case "progress": target = AnyView(TodoHistorySheet(chat: chat))
        case "context": target = AnyView(ContextSettingsView(openStrategies: {}))
        case "index": target = AnyView(IndexSettingsView())
        case "files": target = AnyView(FileHistoryListView(onClose: {}))
        case "receipt": target = AnyView(FileReceiptView(selection:
            FileReceiptSelection(id: request["id"] as! String, chat: chat), onBack: {}))
        case "trace": target = AnyView(TrajectoryView(initialChat: chat, embedded: true))
        case "recovery": target = AnyView(RecoveryView())
        default: throw Refused("page")
        }
        // 从不排序、激活或探测本进程之外的窗口，只遍历自己创建的离屏 SwiftUI 容器。
        let frame = NSRect(x: -18000, y: -18000, width: 1240, height: 900)
        let container = NSWindow(contentRect: frame, styleMask: .borderless, backing: .buffered, defer: true)
        container.isReleasedWhenClosed = false
        let view = NSHostingView(rootView: target.environmentObject(store))
        container.contentView = view
        window = container
        view.layoutSubtreeIfNeeded()
        pump(0.4)
        view.layoutSubtreeIfNeeded()
        return try snapshot(container, request)
    }
    func snapshot(_ container: NSWindow, _ request: Fields) throws -> Fields {
        let app = NSApplication.shared
        guard let view = container.contentView else { throw Refused("content") }
        view.layoutSubtreeIfNeeded()
        guard let bitmap = view.bitmapImageRepForCachingDisplay(in: view.bounds) else { throw Refused("render") }
        view.cacheDisplay(in: view.bounds, to: bitmap)
        let pixels = bitmap.bitmapData!
        let bytes = bitmap.bytesPerRow * bitmap.pixelsHigh
        let colors = Set(stride(from: 0, to: bytes, by: 127).map { pixels[$0] })
        func nodes(_ node: NSView) -> [NSView] { [node] + node.subviews.flatMap(nodes) }
        let descendants = nodes(view)
        let digest = SHA256.hash(data:Data(bytes:pixels,count:bytes)).map { String(format:"%02x",$0) }.joined()
        var visited = Set<ObjectIdentifier>(), ids = Set<String>()
        var controls = [String: NSAccessibilityProtocol]()
        func visit(_ node: Any, _ depth: Int) {
            guard depth < 38, visited.count < 2000, let item = node as? NSAccessibilityProtocol,
                  visited.insert(ObjectIdentifier(item)).inserted else { return }
            if let id = item.accessibilityIdentifier(), !id.isEmpty {
                ids.insert(id)
                controls[id] = item
            }
            for child in item.accessibilityChildren() ?? [] { visit(child,depth+1) }
        }
        for child in descendants { visit(child, 0) }
        let requested = request["press"] as? String ?? ""
        var pressed = false
        if requested == "index.pause" || requested == "trajectory.refresh" || requested.hasPrefix("trajectory.event.") {
            pressed = controls[requested]?.accessibilityPerformPress() == true
            pump(0.35)
        }
        guard !container.isVisible && !container.isKeyWindow && !app.isActive else { throw Refused("visible") }
        return ["page": request["page"]!, "visible": container.isVisible, "children": view.accessibilityChildren()?.count ?? 0,
                "nodes":descendants.count, "colors":colors.count, "ids":ids.sorted(), "pressed":pressed, "pixelHash":digest,
                "width": view.frame.width, "height": view.frame.height]
    }
}
