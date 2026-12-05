import SwiftUI

struct DeploymentConfirmationView: View {
  let review: ModelDeploymentReview
  let issue: String?
  let working: Bool
  let cancel: () -> Void
  let confirm: () -> Void

  var body: some View {
    VStack(alignment: .leading, spacing: 16) {
      Text("确认已保存的部署声明").font(.title2.bold())
      ScrollView {
        VStack(alignment: .leading, spacing: 12) {
          LabeledContent("模型配置", value: review.profile.name)
          LabeledContent("配置 ID", value: review.profile.id)
          LabeledContent("保存版本", value: String(review.revision))
          LabeledContent("服务地址", value: review.profile.endpoint)
          LabeledContent("模型 ID", value: review.profile.model)
          LabeledContent("协议", value: review.profile.protocolName)
          LabeledContent("服务商引用", value: review.profile.providerID ?? "独立连接")
          LabeledContent("认证方式", value: review.profile.authentication ?? "auto")
          LabeledContent("凭据引用", value: review.profile.credentialID ?? "未指定独立引用")
          LabeledContent("凭据版本", value: String(review.profile.credentialRevision ?? 0))
          LabeledContent("环境凭据引用", value: review.profile.keyEnvironment ?? "未指定")
          Divider()
          LabeledContent("声明：部署窗口", value: tokens(review.profile.deploymentLimit))
            .accessibilityIdentifier("model.deployment.review.window")
          LabeledContent("声明：部署最大输出", value: tokens(review.profile.outputLimit))
            .accessibilityIdentifier("model.deployment.review.output")
          Text("确认仅记录以上已保存的声明，不会保存编辑中的数值。未知项仍保持未知。")
          Divider()
          Text("服务观察（独立来源）").font(.headline)
          if let service = review.profile.capabilitiesRecord {
            LabeledContent("服务总窗口", value: service.contextLimit > 0 ? "\(service.contextLimit) tokens" : "未知（0）")
            LabeledContent("服务最大输出", value: service.outputLimit > 0 ? "\(service.outputLimit) tokens" : "未知（0）")
            LabeledContent("模型版本锚点", value: service.modelRevision ?? "服务未报告")
            LabeledContent("Tokenizer 版本锚点", value: service.tokenizerRevision ?? "服务未报告")
            LabeledContent("协议投影版本", value: service.binding.protocolRevision)
          } else {
            Text("没有当前连接的服务观察；模型与 Tokenizer 版本未知。")
          }
          Text("用户确认不是服务报告、部署实测、资源推荐或精确 token 计量。实际预算仍取模型、部署与客户端限制的交集。连接、声明、凭据或已知版本变化后需要重新审核。")
            .font(.callout).foregroundStyle(.secondary)
        }.textSelection(.enabled)
      }
      if let issue { Text(issue).foregroundStyle(.orange).fixedSize(horizontal: false, vertical: true) }
      HStack {
        Button("取消", action: cancel).keyboardShortcut(.cancelAction)
          .accessibilityIdentifier("model.deployment.review.cancel").disabled(working)
        Spacer()
        if working { ProgressView("正在记录确认…").controlSize(.small) }
        Button("确认以上保存声明", action: confirm)
          .accessibilityIdentifier("model.deployment.review.confirm")
          .disabled(working || issue != nil)
      }
    }
    .padding(24).frame(width: 640, height: 650)
    .interactiveDismissDisabled(working)
  }

  private func tokens(_ value: Int?) -> String {
    guard let value, value > 0 else { return "未知（0）" }
    return "\(value) tokens"
  }
}
