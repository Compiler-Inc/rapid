import Foundation
@MainActor class OnMain: NSObject
{
    @objc var stored = 1
    @objc dynamic var dyn = 1
    @objc var computed: Int { get { seen("get"); return 1 }
        set { seen("set") } }
    @objc
    var short: Int
    { seen("short"); return 2 }
    @objc func plain() { seen("plain") }
    @objc static func stat() { seen("stat") }
    @objc nonisolated func free() { seen("free") }
    @objc nonisolated var freeVar: Int { 1 }
    @objc func fails() throws { seen("fails") }
    @objc init(n: Int) { super.init(); seen("init n") }
    @objc convenience init(m: Int) { self.init(n: m); seen("init m") }
    @objc subscript(i: Int) -> Int { get { 1 } set { seen("subscript") } }
    deinit {}
}
