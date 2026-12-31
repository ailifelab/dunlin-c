import CDesktop

func grantIsActive(_ status: String) -> Bool {
  dl_grant_is_active(status, status.utf8.count) != 0
}

final class NativeGrantCancellation {
  let raw: OpaquePointer? = dl_grant_cancellation_open()

  deinit { dl_grant_cancellation_close(raw) }

  func request(_ id: Int64) -> Bool {
    id > 0 && dl_grant_cancellation_request(raw, UInt64(id)) == 1
  }
}

struct GrantCancellationOwner {
  let control: NativeGrantCancellation
  let cancel: () -> Void

  func request(_ id: Int64) -> Bool {
    guard control.request(id) else { return false }
    cancel()
    return true
  }
}

func grantStatusText(status:String,allowed:Bool)->String {
  switch status {
  case "awaiting":return appText("grant_cancellation.wait_confirmation_e5d2184f2")
  case "interrupted":return appText("grant_cancellation.interrupted_expiry_05402fa46")
  case "denied":return appText("grant_cancellation.rejected_f098218a3")
  case "expired":return appText("grant_cancellation.single_expired_1fd6373aa")
  default:return allowed ? appText("grant_cancellation.call_only_7195ff8b1"):appText("grant_cancellation.unauthorized_94bc3d40d")
  }
}
