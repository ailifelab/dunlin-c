import Foundation

// This snapshot is prepared from the saved registry, never from an editor draft.
// Only dc_confirm_model_deployment can establish the persisted origin.
struct ModelDeploymentReview: Identifiable, Equatable, Sendable {
  let id = UUID()
  let epoch: Int64
  let revision: Int64
  let profile: ModelProfile

  func matches(_ current: ModelProfile?, epoch: Int64, revision: Int64) -> Bool {
    self.epoch == epoch && self.revision == revision && current == profile
  }

  var declarationJSON: String? {
    guard let data = try? JSONSerialization.data(withJSONObject: [
      "contextLimit": profile.deploymentLimit ?? 0,
      "outputLimit": profile.outputLimit ?? 0,
    ], options: .sortedKeys) else { return nil }
    return String(data: data, encoding: .utf8)
  }
}

extension ModelProfile {
  // A decoded record alone confers no authority. The C registry owns route
  // authentication/invalidation. These extra checks avoid pinning an old
  // projection beside edited declarations or newer known service revisions.
  var confirmedDeploymentRecord: ModelCapabilityRecord? {
    guard deploymentCapabilityIssue == nil,
      let record = deploymentCapabilitiesRecord, record.schemaVersion == 1,
      record.source.kind == "deployment_confirmed",
      let revision = deploymentCapabilitiesRevision, revision.utf8.count == 64,
      revision.utf8.allSatisfy({ (48...57).contains($0) || (97...102).contains($0) }),
      record.binding.modelID == model, record.binding.providerID == (providerID ?? ""),
      record.binding.protocolRevision == "dunlin-context-projection@1:" + protocolName,
      record.contextLimit == UInt64(max(0, deploymentLimit ?? 0)),
      record.outputLimit == UInt64(max(0, outputLimit ?? 0)),
      record.contextLimit > 0 || record.outputLimit > 0,
      record.inputLimit == 0, record.inputModalities.isEmpty,
      record.modelRevision == capabilitiesRecord?.modelRevision,
      record.tokenizerRevision == capabilitiesRecord?.tokenizerRevision
    else { return nil }
    return record
  }

  func hasSameDeploymentRoute(as other: ModelProfile) -> Bool {
    id == other.id && endpoint == other.endpoint && model == other.model
      && protocolName == other.protocolName && providerID == other.providerID
      && authentication == other.authentication && credentialID == other.credentialID
      && credentialRevision == other.credentialRevision && keyEnvironment == other.keyEnvironment
  }
}
