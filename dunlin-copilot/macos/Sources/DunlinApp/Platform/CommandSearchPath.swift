import Foundation

// Finder and Xcode often launch with only the system PATH. The native host
// supplies its command search path before opening stores or starting workers;
// shared C inventory still checks the real filesystem and executes no program.
enum NativeCommandSearchPath {
  static func value(inherited: String?) -> String {
    var path = inherited.flatMap { $0.isEmpty ? nil : $0 } ?? "/usr/bin:/bin:/usr/sbin:/sbin"
    var directories = Set(path.split(separator: ":").map(String.init))
    for directory in ["/opt/homebrew/bin", "/usr/local/bin"] {
      if directories.insert(directory).inserted { path += ":" + directory }
    }
    return path
  }

  private static let installation: Void = {
    setenv("PATH", value(inherited: ProcessInfo.processInfo.environment["PATH"]), 1)
  }()

  static func install() {
    _ = installation
  }
}
