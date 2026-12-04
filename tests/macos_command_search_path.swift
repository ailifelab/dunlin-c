import Foundation

@main struct NativeSearchPathCheck {
  static func main() {
    let system = "/usr/bin:/bin:/usr/sbin:/sbin"
    precondition(NativeCommandSearchPath.value(inherited: system)
      == system + ":/opt/homebrew/bin:/usr/local/bin")
    let custom = "/owned/tools:/opt/homebrew/bin:/usr/bin:/usr/local/bin"
    precondition(NativeCommandSearchPath.value(inherited: custom) == custom)
    precondition(NativeCommandSearchPath.value(inherited: nil)
      == NativeCommandSearchPath.value(inherited: ""))
    precondition(NativeCommandSearchPath.value(inherited: "/owned/with space/bin::/bin")
      .hasPrefix("/owned/with space/bin::/bin:"))
    print("PASS host PATH preserves inherited lookup order, appends native developer locations once, and has an explicit system fallback. No program execution or path provenance claim.")
  }
}
