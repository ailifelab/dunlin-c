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
    case "service_reported": return appText("model_capability_record.catalogue_observation_services_5b9a654ab")
    case "deployment_confirmed": return appText("model_capability_record.user_identified_deployment_set_ea44ec72e")
    default: return appText("model_capability_record.unverified_declarations_capabi_18399a3f2")
    }
  }
}
