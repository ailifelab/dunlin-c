import SwiftUI

// Host-established status only. The query must not launch commands or authorize
// effects. A successful check never replaces execution-time revalidation.
struct CommandEnvironmentStatus: Decodable {
  enum Backend: String, Decodable { case local, guest, unavailable }
  struct Local: Decodable {
    let available: Bool
    let reason: String?
  }
  struct Guest: Decodable { let configured: Bool }
  let backend: Backend
  let local: Local
  let guest: Guest

  var isConsistent: Bool {
    switch backend {
    case .local: return local.available && !guest.configured
    case .guest: return guest.configured
    case .unavailable: return !local.available && !guest.configured
    }
  }
}

struct SettingsCommandEnvironment: View {
  @EnvironmentObject private var store: WorkspaceStore
  @State private var status: CommandEnvironmentStatus?
  @State private var checking = false
  @State private var issue = ""
  @State private var requestID = UUID()

  var body: some View {
    VStack(alignment: .leading, spacing: 16) {
      SettingsPanel("当前状态") {
        if checking {
          ProgressView("正在检查命令执行环境…")
            .accessibilityIdentifier("command-environment.checking")
        } else if let status {
          LabeledContent("当前执行器", value: backendName(status.backend))
            .accessibilityIdentifier("command-environment.status")
          Text("本机命令执行器：" + (status.local.available ? "可用" : "不可用"))
            .accessibilityIdentifier("command-environment.local-status")
          if !status.local.available {
            Text(localIssue(status.local.reason)).foregroundStyle(.secondary)
              .accessibilityIdentifier("command-environment.local-issue")
          }
          if status.backend == .guest {
            Text("已配置独立虚拟机。模板加载不代表虚拟机中的工作区服务已就绪，首次运行前仍须完成服务设置。")
          } else if status.backend == .local {
            Text("本机命令组件由完整客户端提供，无需选择虚拟机目录。关联项目后，可按当前聊天权限发起命令。")
          } else {
            Text("当前没有可用的命令执行器，命令不会运行。工作区只读文件工具的可用性单独判断。")
          }
        } else if !issue.isEmpty {
          Text(issue).foregroundStyle(.orange)
            .accessibilityIdentifier("command-environment.status-error")
        }
        Button("重新检查", action: refresh)
          .disabled(checking || store.handle == nil)
          .accessibilityIdentifier("command-environment.refresh")
        Text("检查状态不会执行命令或授予权限；执行时仍会重新校验组件、工作区和当前聊天权限。")
          .font(.callout).foregroundStyle(.secondary)
      }
      SettingsPanel("启用方式") {
        Text("本机执行：使用包含本机命令组件的完整 Dunlin Copilot，重新打开后在“设置 → 命令执行环境”检查状态。组件缺失或签名不通过时，请重新构建或安装完整客户端。")
        Text("独立虚拟机：选择已准备好的目录，重新打开客户端后检查加载状态。选择目录不会自动安装或启动虚拟机。")
        if store.commandTemplateNeedsRestart {
          Text("新目录已登记，尚未用于当前执行器。重新打开客户端后会检查并加载。")
            .foregroundStyle(.secondary)
            .accessibilityIdentifier("command-environment.restart")
        }
        if let template = store.commandTemplate {
          LabeledContent("已登记的虚拟机目录", value: template.path)
            .textSelection(.enabled)
        }
        Button("选择已准备好的目录…", action: store.chooseCommandTemplate)
          .accessibilityIdentifier("command-environment.choose")
        if !store.commandTemplateError.isEmpty {
          Text(store.commandTemplateError).foregroundStyle(.secondary)
        }
        Text("虚拟机模板由应用维护者使用 Dunlin 安装器准备。在虚拟机中完成 macOS 首次设置、安装 Dunlin 工作区服务并关机后，再选择目录。")
          .font(.callout).foregroundStyle(.secondary)
      }
    }
    .frame(maxWidth: .infinity, alignment: .leading)
    .task(id: store.identityEpoch) { refresh() }
    .onDisappear { requestID = UUID(); checking = false; status = nil }
  }

  private func refresh() {
    let attempt = UUID()
    requestID = attempt
    status = nil
    issue = ""
    guard let handle = store.handle else {
      checking = false
      issue = "本地服务尚未就绪，无法取得执行环境状态。请稍后重新检查。"
      return
    }
    let epoch = store.identityEpoch
    checking = true
    store.workspaceRequest(["op": "command.environment.status"], as: CommandEnvironmentStatus.self) { reply in
      guard requestID == attempt, store.identityEpoch == epoch, store.handle === handle else { return }
      checking = false
      guard reply.ok, let result = reply.data, result.isConsistent else {
        issue = "无法取得可验证的执行环境状态。请使用完整客户端构建，并重新检查。"
        return
      }
      status = result
    }
  }

  private func backendName(_ backend: CommandEnvironmentStatus.Backend) -> String {
    switch backend {
    case .local: return "本机项目命令"
    case .guest: return "独立虚拟机"
    case .unavailable: return "不可用"
    }
  }

  private func localIssue(_ reason: String?) -> String {
    switch reason {
    case "unsupported_host": return "当前宿主不提供本机命令执行器。"
    case "signature_invalid": return "本机命令组件签名检查未通过，命令不会运行。"
    case "helper_unavailable": return "本机命令组件缺失或不可验证，请使用完整客户端。"
    default: return "本机命令组件尚不可用；没有据此推断工作区文件不可访问。"
    }
  }
}
