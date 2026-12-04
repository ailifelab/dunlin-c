import CDesktop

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
  case "awaiting":return "等待确认"
  case "interrupted":return "已中断 · 已失效"
  case "denied":return "已拒绝"
  case "expired":return "单次 · 已失效"
  default:return allowed ? "仅限当前调用":"未授权"
  }
}
