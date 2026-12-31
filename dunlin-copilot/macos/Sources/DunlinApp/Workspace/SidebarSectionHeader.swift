import AppKit
import SwiftUI

// NSTableView section labels do not reliably forward SwiftUI onHover. Keep the
// tracking area and keyboard focus on the actual native header/buttons.
struct SidebarSectionHeader: NSViewRepresentable {
  @Environment(\.isEnabled) private var enabled
  @Environment(\.locale) private var locale
  let title: String
  let manage: () -> Void
  let add: () -> Void
  var canAdd = true
  func makeCoordinator() -> Coordinator { Coordinator(self) }
  func makeNSView(context:Context) -> HoverHeader {
    let view=HoverHeader();view.orientation = .horizontal;view.distribution = .fill;view.alignment = .centerY;view.spacing=4
    view.setAccessibilityElement(true);view.setAccessibilityRole(.group);view.setAccessibilityLabel(title)
    view.edgeInsets=NSEdgeInsets(top:0,left:0,bottom:0,right:12)
    let label=NSTextField(labelWithString:title);label.font = .preferredFont(forTextStyle: .headline);label.textColor = .secondaryLabelColor;label.setContentHuggingPriority(.defaultLow,for:.horizontal);label.setContentCompressionResistancePriority(.defaultLow,for:.horizontal)
    view.addArrangedSubview(label)
    for (caption,symbol,id,action) in [(appText("sidebar_section_header.management_projects_302f96cfa"),"ellipsis","project.manage",#selector(Coordinator.manageProjects)),(appText("project_views.new_item_0e1a70403"),"plus","project.add",#selector(Coordinator.addProject))] {
      let button=HeaderButton();button.header=view;button.image=NSImage(systemSymbolName:symbol,accessibilityDescription:caption);button.symbolConfiguration = .init(pointSize:12,weight:.regular);button.toolTip=caption;button.isBordered=false;button.setButtonType(.momentaryPushIn);button.target=context.coordinator;button.action=action;button.setAccessibilityElement(true);button.setAccessibilityRole(.button);button.setAccessibilityLabel(caption);button.setAccessibilityIdentifier(id);button.widthAnchor.constraint(equalToConstant:24).isActive=true;button.heightAnchor.constraint(equalToConstant:26).isActive=true;view.addArrangedSubview(button)
    }
    view.setAccessibilityChildren(view.arrangedSubviews)
    updateNSView(view,context:context);return view
  }
  func sizeThatFits(_ proposal:ProposedViewSize,nsView:HoverHeader,context:Context)->CGSize? { CGSize(width:proposal.width ?? 220,height:30) }
  func updateNSView(_ view:HoverHeader,context:Context) {
    context.coordinator.parent=self
    (view.arrangedSubviews.first as? NSTextField)?.stringValue=title
    // 标题与图标是 AppKit 对象，切换语言时需要同步给辅助功能和悬停提示。
    view.setAccessibilityLabel(title)
    for button in view.arrangedSubviews.compactMap({$0 as? NSButton}) {
      let caption = button.accessibilityIdentifier() == "project.manage"
        ? appText("sidebar_section_header.management_projects_302f96cfa") : appText("project_views.new_item_0e1a70403")
      button.setAccessibilityLabel(caption)
      button.toolTip = caption
      button.isEnabled = enabled && (button.accessibilityIdentifier() != "project.add" || canAdd)
    }
    view.refresh()
  }
  final class Coordinator:NSObject {
    var parent:SidebarSectionHeader
    init(_ parent:SidebarSectionHeader){self.parent=parent}
    @objc func manageProjects(){parent.manage()}
    @objc func addProject(){parent.add()}
  }
}
final class HoverHeader:NSStackView {
  private var tracking:NSTrackingArea?
  private var hovering=false
  override var acceptsFirstResponder:Bool {true}
  override func updateTrackingAreas(){
    if let tracking {removeTrackingArea(tracking)}
    tracking=NSTrackingArea(rect:.zero,options:[.mouseEnteredAndExited,.activeAlways,.inVisibleRect],owner:self,userInfo:nil)
    addTrackingArea(tracking!);super.updateTrackingAreas()
  }
  override func mouseEntered(with event:NSEvent){hovering=true;refresh()}
  override func mouseExited(with event:NSEvent){hovering=false;refresh()}
  override func mouseDown(with event:NSEvent){window?.makeFirstResponder(self);refresh()}
  override func becomeFirstResponder()->Bool {refresh(focused:true);return true}
  override func resignFirstResponder()->Bool {DispatchQueue.main.async {[weak self] in self?.refresh()};return true}
  func refresh(focused:Bool=false){
    let responder=window?.firstResponder as? NSView
    let shown=hovering || focused || responder === self || responder?.isDescendant(of:self) == true || NSWorkspace.shared.isVoiceOverEnabled
    for button in arrangedSubviews.compactMap({$0 as? NSButton}) {button.alphaValue=shown ? 1:0}
  }
}
final class HeaderButton:NSButton {
  weak var header:HoverHeader?
  override func becomeFirstResponder()->Bool {let result=super.becomeFirstResponder();if result {header?.refresh(focused:true)};return result}
  override func resignFirstResponder()->Bool {let result=super.resignFirstResponder();DispatchQueue.main.async {[weak self] in self?.header?.refresh()};return result}
}
