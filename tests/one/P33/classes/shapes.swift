// Classes of every form whose records are known when the file is compiled.
import Foundation

class A {
    var x: Int
    let s: String
    init(x: Int, s: String) { self.x = x; self.s = s }
    init() { x = 1; s = "a" }
    func f() -> Int { return x }
    class func g() -> Int { return 10 }
    static func h() -> Int { return 20 }
    subscript(i: Int) -> Int { return i + x }
}
class B: A {
    var y: Bool = true
    weak var w: A?
    override func f() -> Int { return 2 }
    func m() -> Int { return 3 }
    override class func g() -> Int { return 11 }
    override init() { super.init() }
}
final class C {
    var z: UInt8 = 3
    var big: Int32 = 5
    func f() -> Int { return 7 }
    deinit { gone += 1 }
}
final class D: B {
    var own: Int = 9
    override func f() -> Int { return 30 }
    override func m() -> Int { return 31 }
}
class Empty {}
final class Closed { private var a: Int = 1; private func p() -> Int { return a }; func q() -> Int { return p() } }
class Outer { class Inner { var i: Int = 1; func f() -> Int { return i } } }
private class Hidden { var a: Int = 1; func f() -> Int { return a } }
open class Open { public var a: Int = 1; public init() {}; open func f() -> Int { return a }; public func p() -> Int { return 2 } }
var gone: Int = 0
func hidden() -> Int { return Hidden().f() }
struct Gone: Error {}
class Stern { init(ok: Bool) throws { if !ok { throw Gone() } } }
final class Told { let n: Int; init(_ n: Int) { self.n = n }; deinit { gone += n } }
class Strict: Stern {
    let a: Told, b: Told?, n: Int, text: String, f: () -> Int
    weak var w: Told?
    unowned let u: Told
    init(_ t: Told, ok: Bool) throws {
        a = Told(100); b = Told(1000); n = 4; text = "t"; u = t; w = t
        f = { t.n }
        try super.init(ok: ok)
    }
}
class Props {
    var seen: Int = 0 { didSet { gone += 1 } }
    var made: Int { get { return seen * 2 } set { seen = newValue } }
    var only: Int { return 5 }
    class var shared: Int { return 6 }
    static let one: Int = 7
    final var fixed: Int = 8
    final func last() -> Int { return fixed }
    let pair: (Int8, Double) = (1, 2.5)
    required init() {}
    convenience init(seen: Int) { self.init(); self.seen = seen }
    func later() async -> Int { return seen }
    private func own() -> Int { return 1 }
    fileprivate var hush: Int = 2
    private(set) var half: Int = 3
    func use() -> Int { return own() + hush + half }
}
class Props2: Props {
    override var seen: Int { didSet { gone += 10 } }
    override var made: Int { get { return 1 } set { gone += newValue } }
    override var only: Int { return 50 }
    override class var shared: Int { return 60 }
    override func later() async -> Int { return 70 }
    required init() { super.init() }
}
class Root: NSObject {
    var a: Int = 1
    var s: String = "s"
    func plain() -> Int { return a }
    @objc func shown() -> Int { return a + 1 }
    @objc dynamic func moved() -> Int { return a + 2 }
    @objc dynamic var live: Int = 3
}
class Leaf: Root {
    var t: Told = Told(5)
    override func plain() -> Int { return 20 }
    override func shown() -> Int { return 21 }
    override func moved() -> Int { return 22 }
    deinit { gone += 1 }
}
@objc(PlainName) class Named: NSObject { var b: Bool = true }
@objcMembers final class Members: NSObject { var i: Int32 = 4; func twice() -> Int32 { return i * 2 } }
actor Counter {
    var n: Int = 1
    let name: String = "counter"
    func next() -> Int { n += 1; return n }
    nonisolated func still() -> Int { return 9 }
}
