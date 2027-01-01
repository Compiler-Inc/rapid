import Foundation
final class Obj: NSObject { @objc var title: String = "t"; @objc func run(_ n: Int, name: String) -> String { let r = "\(name)\(n)"; return r } }
@main struct M { static func main() { let o = Obj(); print(o.run(2, name: "z"), o.title) } }
