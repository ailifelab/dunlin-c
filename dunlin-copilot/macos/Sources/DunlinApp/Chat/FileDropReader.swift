import AppKit
import UniformTypeIdentifiers

enum FileDropReader {
  enum Failure: Error { case unreadable, limit }
  static let type = UTType.fileURL.identifier
  private final class Batch: @unchecked Sendable {
    let lock = NSLock()
    var urls: [URL?]
    var pending: IndexSet
    var completion: ((Result<[URL], Failure>) -> Void)?
    init(count: Int, completion: @escaping (Result<[URL], Failure>) -> Void) {
      urls = Array(repeating: nil, count: count)
      pending = IndexSet(integersIn: 0..<count)
      self.completion = completion
    }
    func resolve(_ index: Int, url: URL?) {
      lock.lock()
      // 同一项重复回调不能扣减其他项的等待次数，失败的项也只处理一次。
      guard let done = completion, pending.remove(index) != nil else { lock.unlock(); return }
      urls[index] = url
      guard pending.isEmpty else { lock.unlock(); return }
      let result = urls.compactMap { $0 }
      let complete = result.count == urls.count
      completion = nil
      // 定时器仍会持有批次对象，完成后立即释放已读取的路径。
      urls.removeAll()
      lock.unlock()
      DispatchQueue.main.async { done(complete ? .success(result) : .failure(.unreadable)) }
    }
    func timeout() {
      lock.lock()
      let done = completion
      completion = nil
      urls.removeAll()
      pending.removeAll()
      lock.unlock()
      done?(.failure(.unreadable))
    }
  }
  static func read(_ providers: [NSItemProvider],
    timeout: TimeInterval = 15,
    completion: @escaping (Result<[URL], Failure>) -> Void) -> Bool {
    let files = providers.filter { $0.hasItemConformingToTypeIdentifier(type) }
    guard !files.isEmpty else { return false }
    guard files.count <= 64 else {
      DispatchQueue.main.async { completion(.failure(.limit)) }; return true
    }
    let batch = Batch(count: files.count, completion: completion)
    DispatchQueue.main.asyncAfter(deadline: .now() + timeout) { batch.timeout() }
    for (index, provider) in files.enumerated() {
      provider.loadItem(forTypeIdentifier: type, options: nil) { item, error in
        var url: URL?
        if error == nil {
          if let value = item as? URL { url = value }
          else if let data = item as? Data, data.count <= 16384 {
            url = URL(dataRepresentation: data, relativeTo: nil)
          } else if let value = item as? String, value.utf8.count <= 16384 {
            url = URL(string: value)
          }
        }
        // 后续只使用本机绝对路径，不能把含额外 URL 成分或空字节的地址截成另一份文件。
        if let value = url, value.isFileURL, value.path.hasPrefix("/"),
          !value.path(percentEncoded: true).contains("%00"),
          value.user == nil, value.password == nil, value.port == nil,
          value.query == nil, value.fragment == nil,
          value.host == nil || value.host == "" || value.host == "localhost" {
          batch.resolve(index, url: value)
        } else { batch.resolve(index, url: nil) }
      }
    }
    return true
  }
}
