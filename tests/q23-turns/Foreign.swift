import Foundation

@main struct Foreign {
    static func main() {
        let args = CommandLine.arguments
        let root = URL(fileURLWithPath:args[1],isDirectory:true)
        let local = CommandRequestRead.Scope(root:root,directory:root,identity:"local",epoch:Int64(args[2])!)
        let wrong = CommandRequestRead.Scope(root:root,directory:root,identity:"other",epoch:local.epoch)
        precondition(local.isCurrent() && !wrong.isCurrent())
        precondition(CommandRequestRead.read("pages",scope:local) == .unavailable)
        precondition(CommandRequestRead.read("pages",scope:wrong) == .unavailable)
        print("PASS B05 production Swift reader rejects another host process and identity")
    }
}
