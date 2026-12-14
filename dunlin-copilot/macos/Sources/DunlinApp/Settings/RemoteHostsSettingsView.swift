import SwiftUI

private struct RegisteredRemoteHost: Codable, Identifiable {
  var id: String { name }
  var name: String
  var host: String
  var port: Int
  var user: String
  var identity: String
  var known_hosts: String
  var revision: Int64
}
struct RemoteHostsSettingsView: View {
  @EnvironmentObject var store: WorkspaceStore
  @State private var hosts: [RegisteredRemoteHost] = []
  @State private var name = ""
  @State private var host = ""
  @State private var port = "22"
  @State private var user = ""
  @State private var identity = ""
  @State private var knownHosts = ""
  @State private var revision: Int64 = 0
  @State private var working = false
  @State private var issue = ""
  var body: some View {
    VStack(alignment: .leading, spacing: 16) {
      Text("仅当前身份可用。只保存私钥和 known_hosts 的绝对路径，不读取或保存文件内容。")
      Text("ssh_exec 只能选择已登记名称。请求与代理模式逐次审批；完全访问仍保留硬拒绝。命令由远端 shell 解释，取消本地连接不保证远端进程停止。")
        .foregroundStyle(.secondary)
      ForEach(hosts) { value in
        HStack {
          VStack(alignment: .leading) {
            Text(value.name).font(.headline)
            Text("\(value.user)@\(value.host):\(value.port)").foregroundStyle(.secondary)
          }
          Spacer()
          Button("编辑") { edit(value) }
          Button("移除") { remove(value) }
        }
      }
      SettingsPanel(revision == 0 ? "新建主机" : "编辑主机") {
        Grid(alignment: .leading, horizontalSpacing: 16, verticalSpacing: 12) {
          GridRow { Text("名称"); TextField("例如 n100s", text: $name).disabled(revision != 0).accessibilityIdentifier("remote-host.name") }
          GridRow { Text("主机"); TextField("IP 或主机名", text: $host).accessibilityIdentifier("remote-host.host") }
          GridRow { Text("端口"); TextField("22", text: $port).accessibilityIdentifier("remote-host.port") }
          GridRow { Text("用户"); TextField("远程用户名", text: $user).accessibilityIdentifier("remote-host.user") }
          GridRow { Text("私钥路径"); TextField("/绝对路径/私钥", text: $identity).accessibilityIdentifier("remote-host.identity") }
          GridRow { Text("known_hosts 路径"); TextField("/绝对路径/known_hosts", text: $knownHosts).accessibilityIdentifier("remote-host.known-hosts") }
        }.textFieldStyle(.roundedBorder)
        HStack {
          Spacer()
          Button("新建") { clear() }
          Button("保存远程主机") { save() }.accessibilityIdentifier("remote-host.save")
            .disabled(name.isEmpty || host.isEmpty || user.isEmpty || identity.isEmpty || knownHosts.isEmpty)
        }
      }
      if !issue.isEmpty { Text(issue).textSelection(.enabled).accessibilityIdentifier("remote-host.issue") }
    }
    .disabled(working || store.busy || !store.configurationReady)
    .onAppear { load() }
    .onChange(of: store.identityEpoch) { _, _ in hosts = []; clear(); load() }
  }
  private func clear() {
    name = ""; host = ""; port = "22"; user = ""; identity = ""; knownHosts = ""; revision = 0; issue = ""
  }
  private func edit(_ value: RegisteredRemoteHost) {
    name = value.name; host = value.host; port = String(value.port); user = value.user
    identity = value.identity; knownHosts = value.known_hosts; revision = value.revision; issue = ""
  }
  private func load() {
    working = true
    store.workspaceRequest(["op": "remote_hosts.list"], as: [RegisteredRemoteHost].self) { reply in
      working = false
      if reply.ok { hosts = reply.data ?? [] } else { issue = reply.error ?? "无法读取远程主机。" }
    }
  }
  private func save() {
    guard let number = Int(port), (1...65535).contains(number) else { issue = "端口必须在 1–65535。"; return }
    let fields: [String: Any] = ["name": name, "host": host, "port": number, "user": user, "identity": identity, "known_hosts": knownHosts]
    working = true
    store.workspaceRequest(["op": "remote_hosts.save", "host": fields, "expectedRevision": revision], as: RegisteredRemoteHost.self) { reply in
      working = false
      if reply.ok, let saved = reply.data { edit(saved); issue = "已保存，仅当前身份生效。"; load() }
      else { issue = reply.error ?? "未保存，请核对字段并刷新。" }
    }
  }
  private func remove(_ value: RegisteredRemoteHost) {
    working = true
    store.workspaceRequest(["op": "remote_hosts.remove", "name": value.name, "expectedRevision": value.revision], as: NoData.self) { reply in
      working = false
      if reply.ok { clear(); load() } else { issue = reply.error ?? "未移除，请刷新。" }
    }
  }
}
