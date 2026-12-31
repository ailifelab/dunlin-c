import AppKit
import SwiftUI

// 行内保留展开、主页和属性三个独立目标，标题和文件夹共用同一个可点击区域。
struct ProjectSidebarHeader: NSViewRepresentable {
  private final class ProjectButton: NSButton {
    override func accessibilityPerformPress() -> Bool {
      // 打开项目会重建侧栏行。用当前控件的同一动作同步返回派发结果，
      // 避免模拟按压结束时旧控件已离开列表，辅助功能误报失败后再次派发。
      guard isEnabled, !isHiddenOrHasHiddenAncestor, let window, window.attachedSheet == nil,
        let target, let action else { return false }
      return sendAction(action, to: target)
    }

    override func rightMouseDown(with event: NSEvent) {
      guard let menu else { return super.rightMouseDown(with: event) }
      NSMenu.popUpContextMenu(menu, with: event, for: self)
    }

    override func accessibilityPerformShowMenu() -> Bool {
      guard let menu else { return false }
      return menu.popUp(positioning: nil, at: NSPoint(x: bounds.minX, y: bounds.maxY), in: self)
    }
  }

  @Environment(\.isEnabled) private var enabled
  let project: ProjectRecord
  let selected: Bool
  @Environment(\.backgroundProminence) private var prominence
  // 展开、浏览和管理的准入条件不同，右键菜单与行内按钮保持一致。
  let navigationEnabled: Bool
  let actionsEnabled: Bool
  /* 任何任务运行时仍允许移除本身没有运行中聊天的其他项目。 */
  let removeEnabled: Bool
  let expand: () -> Void
  let properties: () -> Void
  let open: () -> Void
  let remove: () -> Void
  func makeCoordinator() -> Coordinator { Coordinator(self) }
  private var menuActions: [(String, Selector)] {
    [
      (appText("project_sidebar_header.project_home_page_0cadb4909"), #selector(Coordinator.openProject)),
      (appText("project_sidebar_header.item_properties_2ac8aa72c"), #selector(Coordinator.editProject)),
      (appText("project_sidebar_header.visit_ded07da9e"), #selector(Coordinator.revealProject)),
      (appText("project_sidebar_header.remove_item_22821855a"), #selector(Coordinator.removeProject)),
    ]
  }
  func makeNSView(context: Context) -> NSStackView {
    let stack = NSStackView()
    stack.orientation = .horizontal
    stack.alignment = .centerY
    stack.spacing = 2
    stack.setAccessibilityElement(true)
    stack.setAccessibilityRole(.group)
    let menu = NSMenu()
    menu.autoenablesItems = false
    for (title, action) in menuActions {
      let item = NSMenuItem(title: title, action: action, keyEquivalent: "")
      item.target = context.coordinator
      menu.addItem(item)
    }
    stack.menu = menu
    for (index, action) in [#selector(Coordinator.expandProject), #selector(Coordinator.openProject), #selector(Coordinator.editProject)].enumerated() {
      let button = ProjectButton(frame: .zero)
      button.target = context.coordinator
      button.action = action
      button.isBordered = false
      button.setButtonType(.momentaryPushIn)
      button.setAccessibilityElement(true)
      button.setAccessibilityRole(.button)
      button.menu = menu
      button.title = ""
      button.imagePosition = index == 1 ? .imageLeading : .imageOnly
      button.heightAnchor.constraint(equalToConstant: 24).isActive = true
      if index != 1 { button.widthAnchor.constraint(equalToConstant: 20).isActive = true }
      else {
        button.alignment = .left
        button.lineBreakMode = .byTruncatingTail
        button.font = .systemFont(ofSize: 13, weight: .medium)
        button.setContentCompressionResistancePriority(.defaultLow, for: .horizontal)
        button.setContentHuggingPriority(.defaultLow, for: .horizontal)
      }
      stack.addArrangedSubview(button)
    }
    stack.setAccessibilityChildren(stack.arrangedSubviews)
    updateNSView(stack, context: context)
    return stack
  }
  func updateNSView(_ stack: NSStackView, context: Context) {
    context.coordinator.parent = self
    _ = context.environment.locale
    for (item, entry) in zip(stack.menu?.items ?? [], menuActions) where item.title != entry.0 {
      item.title = entry.0
    }
    let buttons = stack.arrangedSubviews.compactMap { $0 as? NSButton }
    guard buttons.count == 3 else { return }
    buttons[0].isEnabled = enabled
    buttons[1].isEnabled = enabled && navigationEnabled
    buttons[2].isEnabled = enabled && actionsEnabled
    // 窗口处于活动状态时，焦点仍可能在详情区。只有选中底色加深时才使用反色图标。
    let highlighted = selected && prominence == .increased
    let tint: NSColor = highlighted ? .alternateSelectedControlTextColor : .labelColor
    for button in buttons { button.contentTintColor = tint }
    if let menu = stack.menu {
      for item in menu.items {
        switch item.action {
        case #selector(Coordinator.openProject): item.isEnabled = enabled && navigationEnabled
        case #selector(Coordinator.removeProject): item.isEnabled = enabled && removeEnabled
        default: item.isEnabled = enabled && actionsEnabled
        }
      }
    }
    buttons[0].image = NSImage(systemSymbolName: project.expanded ? "chevron.down" : "chevron.right", accessibilityDescription: nil)
    buttons[0].symbolConfiguration = .init(pointSize: 10, weight: .semibold)
    let disclosureTitle = project.expanded ? appText("project_sidebar_header.collapse_items_542535933") : appText("project_sidebar_header.launch_project_8143449de")
    buttons[0].toolTip = disclosureTitle
    buttons[0].setAccessibilityLabel(disclosureTitle + " " + project.name)
    buttons[0].setAccessibilityIdentifier("project.disclosure." + project.id)
    buttons[1].image = NSImage(systemSymbolName: project.available ? "folder" : "folder.badge.questionmark", accessibilityDescription: nil)
    buttons[1].symbolConfiguration = .init(pointSize: 13, weight: .regular)
    // AppKit 的无边框按钮不继承 SwiftUI 列表选中行的前景色。
    let paragraph = NSMutableParagraphStyle()
    paragraph.lineBreakMode = .byTruncatingTail
    paragraph.alignment = .left
    buttons[1].attributedTitle = NSAttributedString(string: " " + project.name, attributes: [
      .foregroundColor: tint, .font: NSFont.systemFont(ofSize: 13, weight: .medium), .paragraphStyle: paragraph
    ])
    buttons[1].toolTip = project.path
    buttons[1].setAccessibilityLabel(appText("project_sidebar_header.project_home_page_3b72e1aa6") + project.name)
    buttons[1].setAccessibilityIdentifier("project.home." + project.id)
    buttons[2].image = NSImage(systemSymbolName: "gearshape", accessibilityDescription: nil)
    buttons[2].symbolConfiguration = .init(pointSize: 12, weight: .regular)
    buttons[2].contentTintColor = highlighted ? tint : .secondaryLabelColor
    buttons[2].toolTip = appText("project_sidebar_header.item_properties_46a4a8d0e")
    buttons[2].setAccessibilityLabel(appText("project_sidebar_header.item_properties_94e86bd5d") + project.name)
    buttons[2].setAccessibilityIdentifier("project.settings." + project.id)
    stack.setAccessibilityLabel(project.name)
    stack.toolTip = project.path
  }
  final class Coordinator: NSObject {
    var parent: ProjectSidebarHeader
    init(_ parent: ProjectSidebarHeader) { self.parent = parent }
    @objc func expandProject() { parent.expand() }
    @objc func editProject() { parent.properties() }
    @objc func openProject() { parent.open() }
    @objc func removeProject() { parent.remove() }
    @objc func revealProject() {
      NSWorkspace.shared.activateFileViewerSelecting([URL(fileURLWithPath: parent.project.path, isDirectory: true)])
    }
  }
}
