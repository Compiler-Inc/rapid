import Foundation
class Model: NSObject {
    @objc dynamic var count = 0
    @objc dynamic var name: String? = nil
    dynamic func plain() -> Int { 1 }
    @objc var twice: Int { count * 2 }
    @objc class func keyPathsForValuesAffectingTwice() -> Set<String> { ["count"] }
}
func run() {
    let m = Model()
    let a = m.observe(\.count, options: [.old, .new]) { o, c in print(o.count, c.oldValue ?? -1, c.newValue ?? -1) }
    let b = m.observe(\.name) { o, _ in print(o.name ?? "nil") }
    m.count = 3; m.name = "x"; m.setValue(8, forKey: "count")
    a.invalidate(); m.count = 4
    print(m.value(forKeyPath: #keyPath(Model.twice)) as! Int, m.plain())
    withExtendedLifetime(b) {}
}
