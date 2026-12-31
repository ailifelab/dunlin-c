import Foundation
import SwiftParser
import SwiftSyntax

// 从语法树取每处实参个数，避免正则被插值中的逗号、闭包或嵌套 appText 干扰。
final class TextCalls: SyntaxVisitor {
  // 仅豁免专名、协议、单位和输入示例。新增界面文案应当进语言包。
  static let controls: Set<String> = [
    "Button", "Text", "Label", "Toggle", "Section", "Picker", "Link", "GroupBox",
    "help", "TextField", "SecureField", "Menu", "alert", "accessibilityLabel",
    "accessibilityHint", "confirmationDialog", "ProgressView", "navigationTitle"
  ]
  static let technical: [String: Set<String>] = [
    "accessibilityLabel": ["Dunlin Copilot"],
    "Text": ["D", "Dunlin Copilot", "Chat Completions", "Responses", "Ollama", "Gemini",
             "LLMLingua-2", "Anthropic Messages", "Streamable HTTP", "catalog-sources.json"],
    "TextField": ["http://127.0.0.1:18900/v1", "local"],
    "Button": ["64 KiB", "128 KiB", "256 KiB"]
  ]
  let path: String
  let locations: SourceLocationConverter

  init(_ path: String, _ root: SourceFileSyntax) {
    self.path = path
    locations = SourceLocationConverter(fileName: path, tree: root)
    super.init(viewMode: .sourceAccurate)
  }

  override func visit(_ node: FunctionCallExprSyntax) -> SyntaxVisitorContinueKind {
    let control = node.calledExpression.as(MemberAccessExprSyntax.self)?.declName.baseName.text
      ?? node.calledExpression.as(DeclReferenceExprSyntax.self)?.baseName.text
    if let control, Self.controls.contains(control),
       let first = node.arguments.first, first.label == nil || first.label?.text == "verbatim",
       let literal = first.expression.as(StringLiteralExprSyntax.self)?.representedLiteralValue,
       literal.unicodeScalars.contains(where: CharacterSet.letters.contains),
       Self.technical[control]?.contains(literal) != true {
      let position = locations.location(for: node.positionAfterSkippingLeadingTrivia)
      print("\(path):\(position.line)\t-1\t\(control) \(literal.debugDescription)")
    }
    if node.calledExpression.trimmedDescription == "appText" {
      let position = locations.location(for: node.positionAfterSkippingLeadingTrivia)
      let key = node.arguments.first?.expression.trimmedDescription ?? ""
      print("\(path):\(position.line)\t\(node.arguments.count - 1)\t\(key)")
    }
    return .visitChildren
  }
}

for path in CommandLine.arguments.dropFirst() {
  let tree = Parser.parse(source: try String(contentsOfFile: path, encoding: .utf8))
  precondition(!tree.hasError, path)
  TextCalls(path, tree).walk(tree)
}
