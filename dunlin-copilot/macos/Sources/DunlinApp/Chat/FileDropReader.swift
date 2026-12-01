import AppKit
import UniformTypeIdentifiers

enum FileDropReader {
  enum Failure: Error { case unreadable, limit }
  static let type = UTType.fileURL.identifier
  private final class Batch: @unchecked Sendable {
    let lock = NSLock()
    var urls: [URL?]
    var remaining: Int
    var completion: ((Result<[URL], Failure>) -> Void)?
    init(count: Int, completion: @escaping (Result<[URL], Failure>) -> Void) {
      urls = Array(repeating: nil, count: count); remaining = count; self.completion = completion
    }
    func resolve(_ index: Int, url: URL?) {
      lock.lock()
      guard completion != nil else { lock.unlock(); return }
      urls[index] = url; remaining -= 1
      guard remaining == 0 else { lock.unlock(); return }
      let result = urls.compactMap { $0 }, done = completion; completion = nil
      let complete = result.count == urls.count
      lock.unlock()
      DispatchQueue.main.async { done?(complete ? .success(result) : .failure(.unreadable)) }
    }
    func timeout() {
      lock.lock(); let done = completion; completion = nil; lock.unlock()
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
        if let value = url, value.isFileURL,
          value.host == nil || value.host == "" || value.host == "localhost" {
          batch.resolve(index, url: value)
        } else { batch.resolve(index, url: nil) }
      }
    }
    return true
  }
}
