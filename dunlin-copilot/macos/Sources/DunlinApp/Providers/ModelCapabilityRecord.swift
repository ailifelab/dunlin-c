import Foundation

// Read-only projection of the shared C facts record. Persistence and origin
// validation stay in the C registry; decoding this JSON grants no trust.
struct ModelCapabilityRecord: Codable, Hashable, Sendable {
  struct Binding: Codable, Hashable, Sendable {
    let providerID, modelID, deploymentID, protocolRevision: String
  }
  struct Source: Codable, Hashable, Sendable {
    let kind, revision: String
    let observedAt: Int64
  }
  let schemaVersion: Int
  let binding: Binding
  let contextLimit, inputLimit, outputLimit: UInt64
  let modelRevision, tokenizerRevision: String?
  let inputModalities: [String]
  let source: Source

  var sourceDescription: String {
    switch source.kind {
    case "service_reported": return "当前服务的目录观察；属于服务声明，尚非部署实测或精确 token 计量。"
    case "deployment_confirmed": return "用户确认的部署设置；与服务报告和实测能力分别记录。"
    default: return "未经核验的能力声明，不能作为已确认的服务能力。"
    }
  }
}
