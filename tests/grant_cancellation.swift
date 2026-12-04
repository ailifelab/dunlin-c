import CDesktop
import Foundation

// Runs the production Swift wrapper against the actual C control. This host
// controls reply delivery; it does not stand in for native SQL/UI integration.
private final class Root {
  let control = NativeGrantCancellation()
  var cancellations = 0
  var owner: GrantCancellationOwner {
    GrantCancellationOwner(control: control, cancel: { self.cancellations += 1 })
  }
  var requested: Bool { dl_grant_cancellation_requested(control.raw) == 1 }

  func begin(_ id: UInt64) -> OpaquePointer {
    guard let entry = dl_grant_cancellation_begin(control.raw, id) else {
      fatalError("Could not register grant \(id)")
    }
    return entry
  }
}

private final class WeakControl {
  weak var value: NativeGrantCancellation?
  init(_ value: NativeGrantCancellation?) { self.value = value }
}

@main struct GrantCancellationChecks {
  // Only status gating is a host fixture. Matching, retirement and root
  // cancellation below execute the real production Swift/C implementation.
  private static func deliver(_ status: String, id: Int64,
                              to captured: [GrantCancellationOwner]) -> Bool {
    guard ["awaiting", "issued_once"].contains(status) else { return false }
    for owner in captured where owner.request(id) { return true }
    return false
  }

  static func main() {
    delayedReplacement()
    sameRootNextGrant()
    replacementWorker()
    nestedIsolation()
    inactiveAndMissing()
    invalidAndNil()
    capturedLifetime()
    statuses()
    print("PASS actual Swift/C grant cancellation control checks")
  }

  private static func delayedReplacement() {
    let old = Root(), replacement = Root(), unrelated = Root()
    let oldEntry = old.begin(1)
    let captured = [old.owner, unrelated.owner]
    let delayed = { deliver("issued_once", id: 1, to: captured) }
    dl_grant_cancellation_end(oldEntry)
    let replacementEntry = replacement.begin(2)
    defer { dl_grant_cancellation_end(replacementEntry) }
    precondition(!delayed())
    precondition(old.cancellations == 0 && replacement.cancellations == 0 && unrelated.cancellations == 0)
    precondition(!old.requested && !replacement.requested && !unrelated.requested)
    print("PASS delayed old-grant reply cannot cancel a replacement root")
  }

  private static func sameRootNextGrant() {
    let root = Root(), other = Root()
    let ended = root.begin(3), captured = [other.owner, root.owner]
    dl_grant_cancellation_end(ended)
    let next = root.begin(4), foreign = other.begin(5)
    defer { dl_grant_cancellation_end(next); dl_grant_cancellation_end(foreign) }
    precondition(!deliver("issued_once", id: 3, to: captured))
    precondition(root.cancellations == 0 && !root.requested && !other.requested)
    precondition(deliver("issued_once", id: 4, to: captured))
    precondition(root.cancellations == 1 && root.requested)
    precondition(other.cancellations == 0 && !other.requested)
    print("PASS retired grant cannot cancel next tool on same root; active grant cancels only its root")
  }

  private static func replacementWorker() {
    let generation1 = Root(), generation2 = Root()
    let first = generation1.begin(6)
    var workers = ["same-job": generation1.owner]
    let captured = Array(workers.values)
    dl_grant_cancellation_end(first)
    workers["same-job"] = generation2.owner
    let second = generation2.begin(7)
    defer { dl_grant_cancellation_end(second) }
    precondition(!deliver("awaiting", id: 6, to: captured))
    precondition(!deliver("issued_once", id: 7, to: captured))
    precondition(generation1.cancellations == 0 && generation2.cancellations == 0)
    precondition(!generation1.requested && !generation2.requested)
    precondition(deliver("issued_once", id: 7, to: Array(workers.values)))
    precondition(generation1.cancellations == 0 && generation2.cancellations == 1)
    print("PASS captured owner does not retarget replacement worker under reused job key")
  }

  private static func nestedIsolation() {
    let root = Root(), unrelated = Root()
    let parent = root.begin(10), child = root.begin(11), other = unrelated.begin(20)
    defer {
      dl_grant_cancellation_end(parent)
      dl_grant_cancellation_end(child)
      dl_grant_cancellation_end(other)
    }
    precondition(!unrelated.owner.request(11))
    precondition(deliver("awaiting", id: 11, to: [unrelated.owner, root.owner]))
    precondition(root.cancellations == 1 && root.requested)
    precondition(unrelated.cancellations == 0 && !unrelated.requested)
    precondition(dl_grant_cancellation_begin(root.control.raw, 12) == nil)
    print("PASS nested registration targets shared root only; cancelled root refuses new grants")
  }

  private static func inactiveAndMissing() {
    let root = Root(), entry = root.begin(30)
    defer { dl_grant_cancellation_end(entry) }
    for status in ["expired", "denied", "interrupted", "unknown", ""] {
      precondition(!deliver(status, id: 30, to: [root.owner]))
    }
    precondition(!deliver("issued_once", id: 31, to: [root.owner]))
    precondition(!deliver("issued_once", id: 30, to: []))
    precondition(root.cancellations == 0 && !root.requested)
    print("PASS inactive inspection and absent/foreign ownership never cancel")
  }

  private static func invalidAndNil() {
    let root = Root()
    for id in [Int64.min, -1, 0, 999] { precondition(!root.owner.request(id)) }
    precondition(root.cancellations == 0 && !root.requested)
    precondition(dl_grant_cancellation_begin(root.control.raw, 0) == nil)
    precondition(dl_grant_cancellation_begin(nil, 1) == nil)
    precondition(dl_grant_cancellation_request(nil, 1) == 0)
    precondition(dl_grant_cancellation_request(nil, 0) == 0)
    precondition(dl_grant_cancellation_requested(nil) == 0)
    precondition(dl_grant_cancellation_retain(nil) == nil)
    dl_grant_cancellation_end(nil)
    dl_grant_cancellation_close(nil)
    let max = root.begin(UInt64(Int64.max))
    defer { dl_grant_cancellation_end(max) }
    precondition(root.owner.request(Int64.max))
    precondition(root.cancellations == 1 && root.requested)
    print("PASS signed ID bounds and NULL APIs fail closed; maximum positive Swift ID matches")
  }

  private static func capturedLifetime() {
    var control: NativeGrantCancellation? = NativeGrantCancellation()
    let weakControl = WeakControl(control)
    guard let registration = dl_grant_cancellation_begin(control?.raw, 40) else {
      fatalError("Could not register retained owner")
    }
    var cancellations = 0
    var owner: GrantCancellationOwner? = GrantCancellationOwner(control: control!, cancel: { cancellations += 1 })
    control = nil
    precondition(weakControl.value != nil && owner?.request(40) == true && cancellations == 1)
    owner = nil
    precondition(weakControl.value == nil)
    // Registration retains the C control after the Swift wrapper is destroyed.
    dl_grant_cancellation_end(registration)
    print("PASS captured owner retains control; registration outlives Swift wrapper safely")
  }

  private static func statuses() {
    let expected = ["awaiting": "等待确认", "interrupted": "已中断 · 已失效",
                    "denied": "已拒绝", "expired": "单次 · 已失效"]
    for (status, text) in expected {
      for allowed in [false, true] { precondition(grantStatusText(status: status, allowed: allowed) == text) }
    }
    for status in ["issued_once", "unknown", ""] {
      precondition(grantStatusText(status: status, allowed: true) == "仅限当前调用")
      precondition(grantStatusText(status: status, allowed: false) == "未授权")
    }
    print("PASS all grantStatusText cases unchanged")
  }
}
