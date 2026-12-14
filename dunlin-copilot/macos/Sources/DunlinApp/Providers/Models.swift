import AppKit
import CDesktop
import Security
import SwiftUI

struct ModelProfile: Codable, Identifiable, Hashable, Sendable {
  var id = UUID().uuidString
  var name = "本地模型"
  var endpoint = "http://127.0.0.1:8080/v1"
  var model = "local-model"
  var protocolName = "chat"
  var maxOutput = 4096
  var maxRounds: Int?
  var taskTimeoutMs: Int?
  var requestTimeoutMs: Int?
  var toolTimeoutMs: Int?
  var keyEnvironment: String?
  var enableThinking: Bool?
  var systemPrompt: String?
  var chatTemplate: String?
  var authentication: String?
  var credentialRevision: Int?
  var credentialID: String?
  var providerID: String?
  var reasoningSupported: Bool?
  var thinkingToggleSupported: Bool?
  var reasoningCapabilities: [String]?
  var chatVisible: Bool?
  var isChatVisible: Bool { chatVisible != false }
  var reasoningEffort: String?
  var temperature: Double?
  var inputModalities: [String]?
  var keychainID: String { credentialID ?? providerID ?? id }
  var contextLimit: Int?
  var inputLimit: Int?
  var deploymentLimit: Int?
  var outputLimit: Int?
  var advertisedOutputLimit: Int?
  var capabilitiesRecord: ModelCapabilityRecord?
  var capabilitiesRevision: String?
  var capabilityIssue: String?
  // Read-only C registry projections. Saving/importing these cannot confirm a deployment.
  var deploymentCapabilitiesRecord: ModelCapabilityRecord?
  var deploymentCapabilitiesRevision: String?
  var deploymentCapabilityIssue: String?
  var effectiveOutputLimit: Int {
    min(Int(DUNLIN_OUTPUT_TOKENS_MAX), [outputLimit, advertisedOutputLimit].compactMap { $0 }.filter { $0 > 0 }.min() ?? Int(DUNLIN_OUTPUT_TOKENS_MAX))
  }
  var hasValidOutputLimit: Bool {
    maxOutput >= (protocolName == "anthropic" ? 1 : 0) && maxOutput <= effectiveOutputLimit
  }
  var plannedOutput: Int { Int(contextValidation.1.output) }
  var contextBudget: Int?
  var contextPlanningInputLimit: Int?
  var contextAdviceReceipt: ModelAppliedContextAdvice?
  var contextSource: String?
  var contextReserve: Int?
  var compactionStrategy: String?
  var knownInputLimit: Int? {
    guard let inputLimit, inputLimit > 0 else { return nil }
    return inputLimit
  }
  var hasKnownContextWindow: Bool { (contextLimit ?? 0) > 0 || (deploymentLimit ?? 0) > 0 }
  mutating func resetConnectionCapabilities() {
    contextLimit = nil
    inputLimit = nil
    advertisedOutputLimit = nil
    contextSource = nil
    capabilitiesRecord = nil
    capabilitiesRevision = nil
    capabilityIssue = nil
    deploymentCapabilitiesRecord = nil
    deploymentCapabilitiesRevision = nil
    deploymentCapabilityIssue = nil
    contextBudget = nil
    contextPlanningInputLimit = nil
    contextAdviceReceipt = nil
    deploymentLimit = nil
    outputLimit = nil
    inputModalities = nil
    reasoningSupported = nil
    thinkingToggleSupported = nil
    reasoningCapabilities = nil
    reasoningEffort = nil
    temperature = nil
    if protocolName != "chat" {
      enableThinking = nil
      chatTemplate = nil
    }
  }
  private var contextCapabilities: dc_context_capabilities {
    dc_context_capabilities(
      model_limit: UInt64(max(0, contextLimit ?? 0)),
      deployment_limit: UInt64(max(0, deploymentLimit ?? 0)),
      selected_limit: UInt64(max(0, contextBudget ?? 0)), client_limit: 4_194_304,
      output_limit: UInt64(max(0, effectiveOutputLimit)),
      requested_output: UInt64(max(0, maxOutput)),
      overhead_reserve: UInt64(max(0, contextReserve ?? 512)))
  }
  private var contextValidation: (dc_context_status, dc_context_range) {
    var caps = contextCapabilities
    var result = dc_context_range()
    let status = dc_context_budget_with_input_limit(&caps, UInt64(knownInputLimit ?? 0), &result)
    return (status, result)
  }
  var hasContextBudgetConflict: Bool {
    (hasKnownContextWindow || knownInputLimit != nil) && contextValidation.0 == DC_CONTEXT_INVALID
  }
  var contextRange: dc_context_range? {
    guard hasKnownContextWindow else { return nil }
    let (status, result) = contextValidation
    return status == DC_CONTEXT_VALID ? result : nil
  }
  var contextEditorRange: dc_context_range? {
    editorContextRange(choice: contextBudget == 0 ? nil : contextBudget)
  }
  func editorContextRange(choice: Int?, protectedInput: UInt64? = nil) -> dc_context_range? {
    ModelContextBudget.preview(contextCapabilities, inputLimit: UInt64(knownInputLimit ?? 0),
      choice: choice, protectedInput: protectedInput)
  }
  // Planning is editor metadata, absent from the assembled model request. Keep
  // its edits from invalidating the saved-connection protected-input preview.
  func budgetPreviewProfile(matching saved: ModelProfile) -> ModelProfile {
    var preview = self
    preview.contextPlanningInputLimit = saved.contextPlanningInputLimit
    return preview
  }
  func contextRecommendation(protectedInput: UInt64) -> (dc_context_status, dc_context_range) {
    var caps = contextCapabilities
    var result = dc_context_range()
    let serviceWindow = capabilitiesRecord?.source.kind == "service_reported"
      ? capabilitiesRecord?.contextLimit ?? 0 : 0
    let confirmedWindow = confirmedDeploymentRecord?.contextLimit ?? 0
    guard serviceWindow > 0 || confirmedWindow > 0 else { return (DC_CONTEXT_UNKNOWN, result) }
    // The independent authority grants a ceiling. Earlier declared bounds can
    // only reduce the suggestion, including on a profile with a confirmed deployment.
    if serviceWindow > 0 {
      caps.model_limit = caps.model_limit == 0 ? serviceWindow : min(caps.model_limit, serviceWindow)
    }
    if confirmedWindow > 0 {
      caps.deployment_limit = caps.deployment_limit == 0
        ? confirmedWindow : min(caps.deployment_limit, confirmedWindow)
    }
    let status = dc_context_budget_recommend(&caps, UInt64(knownInputLimit ?? 0),
      protectedInput, UInt64(max(0, contextPlanningInputLimit ?? 0)), &result)
    return (status, result)
  }
  @discardableResult mutating func setEditorContextBudget(_ value: Int, protectedInput: UInt64? = nil) -> Bool {
    guard let range = editorContextRange(choice: value, protectedInput: protectedInput) else { return false }
    contextBudget = Int(range.selected)
    return true
  }
}
struct ContextPreferences: Codable, Equatable {
  var shortenToolOutput: Bool?
  var omitHistoryImages: Bool?
  var external: [String:String]?
  var strategy = "semantic"
  var automatic = true
  var threshold = 0.8
  var retainTurns = 2
  var summaryOutput = 1024
  func request(for p:ModelProfile, budget:dc_context_range?) -> [String:Any] {
    var policy: [String:Any] = [
      "modelLimit": p.contextLimit ?? 0, "deploymentLimit": p.deploymentLimit ?? 0,
      "selectedLimit": Int(budget?.selected ?? 0), "outputLimit": p.effectiveOutputLimit,
      "requestedOutput": p.maxOutput, "reserve": p.contextReserve ?? 512,
      "strategy": p.compactionStrategy ?? self.strategy,
      "automatic": self.automatic,
      "shortenToolOutput": shortenToolOutput == true, "omitHistoryImages": omitHistoryImages == true,
      "threshold": self.threshold, "retainTurns": self.retainTurns,
      "summaryOutput": min(self.summaryOutput, budget.map { Int($0.output) } ?? p.plannedOutput),
    ]
    if let input = p.knownInputLimit { policy["inputLimit"] = input }
    if let record = p.capabilitiesRecord, let revision = p.capabilitiesRevision,
       let data = try? JSONEncoder().encode(record),
       let value = try? JSONSerialization.jsonObject(with: data) {
      policy["capabilitiesRevision"] = revision
      policy["modelCapabilities"] = value
    }
    if let record = p.confirmedDeploymentRecord, let revision = p.deploymentCapabilitiesRevision,
       let data = try? JSONEncoder().encode(record),
       let value = try? JSONSerialization.jsonObject(with: data) {
      policy["deploymentCapabilitiesRevision"] = revision
      policy["deploymentCapabilities"] = value
    }
    if policy["strategy"] as? String == "external" { policy["external"] = self.external }
    return policy
  }
}
struct KnowledgePreferences: Codable, Equatable {
  var memory = false
  var rag = false
}
struct DesktopSettings: Codable {
  var profileID: String
  var theme: String
  var showReasoning: Bool
  var context: ContextPreferences?
  var defaultProfileID: String?
  var knowledge: KnowledgePreferences?
  var general: GeneralPreferences?
  var media: MediaPreferences?
  var settingsSection:String?
}
struct Chat: Codable, Identifiable, Hashable {
  let id: String
  let title: String
  let workspace: String
  let workspaceDevice: String?
  let workspaceInode: String?
  let workspaceRevision: Int64?
  let workspaceAvailable: Bool?
  let workspaceAvailability: String?
  let workspaceOrigin: String?
  let project: String
  let archived: Bool
  let pinned: Bool
  let active: Bool
  let modelConfigurationLocked: Bool?
  var locksModelConfiguration: Bool { modelConfigurationLocked ?? active }
  let unsupportedCheckpoint: Bool?
  let model: String
  let created: Int64?
  let updated: Int64?
  let lastStatus: String?
  var statusLabel: String {
    if unsupportedCheckpoint == true { return "不支持的存档格式" }
    if active { return locksModelConfiguration ? "未完成 · 等待恢复" : "结果未知 · 待核对" }
    switch lastStatus {
    case "completed": return "已完成"
    case "cancelled": return "已停止"
    case "failed", "timeout", "denied": return "未完成"
    case "budget_exhausted": return "预算已用尽"
    case "abandoned_unknown": return "已结束 · 结果未知"
    case "abandoned": return "已结束"
    default: return "尚无已完成回合"
    }
  }
}
struct ProjectRecord: Codable, Identifiable, Hashable {
  var id = UUID().uuidString
  var name = ""
  var path = ""
  var instructions = ""
  var model = ""
  var policy = "ask"
  var context: [String] = []
  var expanded = true
  var revision = 0
  var device = ""
  var inode = ""
  var bookmark = ""
  var chatCount = 0
  var available = true
  var availability = ""
}
struct ProjectFile: Codable, Identifiable {
  var id: String { path }
  let path: String
  let name: String
  let directory: Bool
  let size: Int64
}
struct ProjectDocument: Codable, Identifiable {
  var id: String { path }
  let path: String
  let sha256: String
  let text: String
}
struct ProjectReferenceState: Decodable, Identifiable {
  var id: String { path }
  let path: String
  let baselineSHA: String?
  let currentSHA: String?
  let state: String
  var message: String {
    switch state {
    case "current": return "已固定 · 当前版本可访问"
    case "changed": return "文件已更新 · 使用前请重新预览"
    case "unavailable": return "文件不可访问或格式不支持"
    default: return "旧版引用 · 尚未确认文件版本"
    }
  }
}
struct WorkspaceReply<T: Decodable>: Decodable {
  let ok: Bool
  let error: String?
  let data: T?
  let diagnostic: ConfigDiagnostic?
  let isolatedRecoveryTrial: Bool?
  let faultLog: ExtensionFaultLog?
  init(ok: Bool, error: String?, data: T?, diagnostic: ConfigDiagnostic? = nil) {
    self.ok = ok
    self.error = error
    self.data = data
    self.diagnostic = diagnostic
    self.isolatedRecoveryTrial = nil
    self.faultLog = nil
  }
}
struct ExtensionFaultLog: Decodable {
  let nextBeforeID: Int64?
  let rotatedCount: Int64
  let captureFailureCount: Int64
  let rotationPending: Bool
}
struct ConfigDiagnostic: Decodable {
  let code: String
  let path: String?
  let line: Int?
  let column: Int?
  let serverName: String?
  let phase: String?
}
struct ChatMetadata: Decodable {
  let draft: String
  let model: String
}
struct NoData: Decodable {}
struct DesktopIdentity: Codable, Identifiable, Hashable {
  var deletionPending: Bool? = nil
  let id: String
  let name: String
  let kind: String
  let members: [String]
  let hidden: Bool
  let selected: Bool
  let epoch: Int64
  let directory: String
}
struct Message: Codable, Identifiable {
  private var fallbackID = UUID()
  var id: String { sequence.map { "message:\($0)" } ?? fallbackID.uuidString }
  let sequence: Int?
  let sourceHash: String?
  let observation: String?
  let role: String
  let content: String
  var reasoning: String? = nil
  var reasoningKind: String? = nil
  var reasoningUnavailable: Bool? = nil
  var modelName: String? = nil
  var attachment: ChatAttachment? = nil
  var attachments: [ChatAttachment]? = nil
  var committedAttachments: [ChatAttachment] { attachments ?? attachment.map { [$0] } ?? [] }
  var media: [String:String]? = nil
  var reference: [String:String]? = nil
  enum CodingKeys: String, CodingKey {
    case sequence, sourceHash, observation, role, content, reasoning, reasoningKind, reasoningUnavailable, modelName, attachment, attachments, media, reference
  }
}
struct ChatCommit: Decodable {
  let chat: String
  let run: String
  let through: Int
  let settlesModel: Bool
  let titleChanged: Bool?
}
struct SearchHit: Codable, Identifiable {
  var id: String { chat + ":" + String(sequence) }
  let chat: String
  let sequence: Int
  let text: String
  let role: String
  let time: Int64?
  let matchSnippet: String

  var matchedTerms: [String] {
    var remaining = matchSnippet[...]
    var terms: [String] = []
    while let open = remaining.firstIndex(of: "["),
      let close = remaining[remaining.index(after: open)...].firstIndex(of: "]") {
      for word in remaining[remaining.index(after: open)..<close].split(separator: " ") {
        let term = String(word)
        if !terms.contains(term) { terms.append(term) }
      }
      remaining = remaining[remaining.index(after: close)...]
    }
    return terms
  }
}

struct GrantRecord: Identifiable {
  var chat: String
  var id = UUID()
  var tool: String
  var arguments: String
  var allowed: Bool
  var date = Date()
  var recordID: Int64?
  var status = "issued_once"
  var waitMs = 0
  var decided: Int64 = 0
  var ended: Int64 = 0
  var origin: ToolGrantOrigin?
  var execution: ToolGrantExecution?
  var audit: ToolApprovalAudit?
}
struct ToolGrantOrigin: Decodable {
  let kind: String
  let source: String
  let package: String
  let version: String
  let capability: String
  var label: String {
    switch kind {
    case "host": return "宿主工具"
    case "extension": return "插件：\(source) / \(package)" + (version.isEmpty ? "" : " · \(version)")
    case "mcp": return "MCP 服务：\(source)"
    default: return "来源未记录"
    }
  }
}
struct ToolGrantExecution: Decodable {
  let recordID: Int64?
  let stage: String?
  let outcome: String?
  let status: String
  var label: String {
    switch status {
    case "completed", "concluded", "concludes_batch": return "已完成"
    case "cancelled": return "已取消"
    case "denied": return "未获授权，未执行"
    case "unknown": return "结果未知"
    case "interrupted": return "已中断，结果待核对"
    case "unconfirmed": return "结果尚未确认"
    case "not_started": return "尚未开始"
    case "not_executed": return "未执行"
    case "running": return "正在执行"
    case "settling": return "等待结算"
    case "timeout": return "已超时"
    case "failed", "execution_failed": return "执行失败"
    case "invalid_arguments": return "参数错误"
    case "tool_unavailable": return "工具不可用"
    case "budget", "round_paused": return "预算已用尽"
    case "busy": return "暂时无法执行"
    default: return "执行情况未记录或无法关联"
    }
  }
}
struct ToolApprovalAudit: Codable, Equatable {
  let via: String
  let firstApprovedAt: Int64
  let approvedBy: String
  var model: String? = nil
  var reason: String? = nil
  var riskClass: String? = nil
}

struct StoredGrant: Decodable {
  let id: Int64
  let chat: String
  let tool: String
  let arguments: String
  let argsHash: String
  let allowed: Bool
  let status: String
  let started: Int64
  let decided: Int64
  let ended: Int64
  let waitMs: Int
  let origin: ToolGrantOrigin?
  let execution: ToolGrantExecution?
  var audit: ToolApprovalAudit? = nil
}

struct SkillResource: Codable, Hashable {
  let path: String
  let digest: String
  let size: Int
}
struct SkillVersion: Codable, Hashable {
  let version: String
  let digest: String
  let name: String
  let description: String
  let body: String
  let resources: [SkillResource]
  let localPath: String
  let quarantined: Bool
}
struct SkillDependencyIssue: Decodable {
  let package: String
  let version: String
}
struct SkillRow: Decodable, Identifiable {
  var id: String { source + ":" + package }
  let source: String
  let package: String
  let version: String
  let enabled: Bool
  let origin: String
  let blocked: Bool
  let dependencyIssue: SkillDependencyIssue?
  let scopeMode: String
  let selected: SkillVersion?
  let versions: [SkillVersion]
  var requestedHere: Bool { enabled || (scopeMode == "enable" && dependencyIssue != nil) }
}
struct SkillInstall: Decodable {
  let source: String
  let package: String
  let version: String
  let digest: String
}
struct SkillScope: Identifiable {
  let scope: String
  let scopeID: String
  var id: String { scope + scopeID }
}

struct CompactionRecord: Decodable, Identifiable {
  let id: Int64
  let sourceHash: String
  let strategy: String
  let sourceCount: Int
  let beforeBytes: Int
  let afterBytes: Int
  let measureKind: String
  let status: String
  let error: String
  let created: Int64
}

struct ModelProbe: Decodable {
  let ok: Bool
  let httpStatus: Int?
  let listKnown: Bool?
  let modelFound: Bool?
  let contextLimit: Int?
  let inputLimit: Int?
  let outputLimit: Int?
  let source: String?
  let error: String?
  let capabilitiesStored: Bool?
  let capabilityError: String?
  let registry: ConfigRegistry?
}

struct HistoryIndexStatus: Decodable {
  let automaticQuota: Bool
  let paused: Bool
  let available: Bool
  let bytes: Int64
  let quota: Int64
  let documents: Int64
  let pending: Int64
  let prepared: Int64
  let partial: Int64
  let fault: Int
}
