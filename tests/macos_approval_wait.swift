// Compile with the production NativeApproval, Callbacks and grant types.
// No window, OS authorization, or stored credentials.
import Foundation

@main enum ApprovalWaitProbe {
  static func main() {
    for value: Int32 in [-1, 0, 1, 2] {
      let owner = Callbacks()
      let request = NativeApproval()!
      request.present()
      request.finish(value)
      request.finish(1)
      precondition(request.wait(owner) == value)
      precondition(request.wait(owner) == 0)
    }
    for _ in 0..<100 {
      let owner = Callbacks()
      let pending = NativeApproval()!
      let started = DispatchSemaphore(value: 0)
      let finished = DispatchSemaphore(value: 0)
      owner.externalCancelled = { started.signal(); return false }
      DispatchQueue.global().async {
        precondition(pending.wait(owner) == 0)
        finished.signal()
      }
      precondition(started.wait(timeout: .now() + 3) == .success)
      owner.cancel()
      precondition(finished.wait(timeout: .now() + 3) == .success)
      pending.finish(1)
      let other = Callbacks()
      let next = NativeApproval()!
      next.finish(2)
      precondition(next.wait(other) == 2)
      precondition(pending.wait(other) == 0)
    }
    let remote = Callbacks()
    remote.externalCancelled = { true }
    let request = NativeApproval()!
    request.finish(1)
    precondition(request.wait(remote) == 0)
    print("PASS production Swift approval callbacks, cancel wakeup, terminal values, stale and remote cancellation")
  }
}
