import Foundation

// File-based Keychain can display its own ACL or unlock dialog even when a
// caller supplies a silent LAContext. Only an explicit host action invokes
// that backend. Successful access lasts in memory for this app session.
final class LegacyModelVaultSession: @unchecked Sendable {
  private let state = NSLock()
  private let interaction = NSLock()
  private var credentials: [String: String?] = [:]
  private var generation = 0

  func clear() {
    state.lock()
    credentials.removeAll()
    generation &+= 1
    state.unlock()
  }

  private func cached(_ reference: String) -> String?? {
    state.lock()
    defer { state.unlock() }
    return credentials[reference]
  }

  func read<Failure: Error>(
    _ reference: String, allowInteraction: Bool, unavailable: Failure,
    load: () -> Result<String?, Failure>
  ) -> Result<String?, Failure> {
    if let value = cached(reference) { return .success(value) }
    guard allowInteraction else { return .failure(unavailable) }
    interaction.lock()
    defer { interaction.unlock() }
    state.lock()
    let current = generation
    let existing = credentials[reference]
    state.unlock()
    if let existing { return .success(existing) }
    let result = load()
    state.lock()
    defer { state.unlock() }
    guard generation == current else { return .failure(unavailable) }
    if case .success(let value) = result { credentials.updateValue(value, forKey: reference) }
    return result
  }

  func change<Failure: Error>(
    _ reference: String, value: String?, allowInteraction: Bool, unavailable: Failure,
    persist: () -> Result<Void, Failure>
  ) -> Result<Void, Failure> {
    // Clear the old value before any possible mutation or logout.
    guard allowInteraction else {
      invalidate(reference)
      return .failure(unavailable)
    }
    interaction.lock()
    defer { interaction.unlock() }
    state.lock()
    credentials[reference] = nil
    let current = generation
    state.unlock()
    let result = persist()
    state.lock()
    defer { state.unlock() }
    if generation == current, case .success = result {
      credentials.updateValue(value, forKey: reference)
    }
    return result
  }

  func invalidate(_ reference: String) {
    state.lock()
    credentials[reference] = nil
    generation &+= 1
    state.unlock()
  }
}
