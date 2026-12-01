import Foundation

@main
enum LegacyVaultFixture {
  private enum Failure: Error { case blocked, denied }

  static func main() throws {
    let vault = LegacyModelVaultSession()
    var prompts = 0

    func read(_ id: String = "fixture", interactive: Bool, value: Result<String?, Failure> = .success("first")) -> Result<String?, Failure> {
      vault.read(id, allowInteraction: interactive, unavailable: .blocked) {
        prompts += 1
        return value
      }
    }

    precondition(read(interactive: false) == .failure(.blocked) && prompts == 0)
    precondition(read(interactive: true, value: .failure(.denied)) == .failure(.denied))
    precondition(read(interactive: false) == .failure(.blocked) && prompts == 1)
    precondition(read(interactive: true) == .success("first"))
    precondition(read(interactive: true) == .success("first"))
    precondition(read(interactive: false) == .success("first") && prompts == 2)
    precondition(read("other", interactive: false) == .failure(.blocked))
    precondition(read("no-key", interactive: true, value: .success(nil)) == .success(nil))
    precondition(read("no-key", interactive: false) == .success(nil) && prompts == 3)

    try vault.change("fixture", value: "rotated", allowInteraction: true, unavailable: Failure.blocked) {
      precondition(read(interactive: false) == .failure(.blocked))
      return .success(())
    }.get()
    precondition(read(interactive: false) == .success("rotated"))
    try vault.change("fixture", value: nil, allowInteraction: true, unavailable: Failure.blocked) { .success(()) }.get()
    precondition(read(interactive: false) == .success(nil) && prompts == 3)
    vault.clear()
    precondition(read(interactive: false) == .failure(.blocked))
    precondition(vault.read("fixture", allowInteraction: true, unavailable: Failure.blocked) {
      vault.clear()
      return .success("stale")
    } == .failure(.blocked))
    precondition(read(interactive: false) == .failure(.blocked))

    let group = DispatchGroup()
    let lock = NSLock()
    var systemReads = 0
    for _ in 0..<12 {
      DispatchQueue.global().async(group: group) {
        let result = vault.read("concurrent", allowInteraction: true, unavailable: Failure.blocked) {
          lock.lock()
          systemReads += 1
          lock.unlock()
          Thread.sleep(forTimeInterval: 0.04)
          return .success("shared")
        }
        precondition(result == .success("shared"))
      }
    }
    precondition(group.wait(timeout: .now() + 5) == .success && systemReads == 1)
    print("PASS legacy vault: silent misses, one explicit read, rotation, logout, session clear and concurrent reuse")
  }
}
