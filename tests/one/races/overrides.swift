import Foundation
final class Box { var n = 0 }
@globalActor actor G { static let shared = G() }
class B0 { func go() {}; func am() async {}; var p: Int { 1 }; var q = 1; init() {}; init(a: Int) async {} ; class func cf() {} ; subscript(i: Int) -> Int { 1 } }
class D1: B0 { @MainActor override func go() {} }
class D2: B0 { @MainActor override func am() async {} }
class D3: B0 { @MainActor override var p: Int { 2 } }
class D4: B0 { @MainActor override var q: Int { didSet {} } }
class D5: B0 { @MainActor override init() { super.init() } }
class D6: B0 { @MainActor override class func cf() {} }
class D7: B0 { @MainActor override subscript(i: Int) -> Int { 2 } }
@MainActor class M0 { func go() {}; func am() async {}; init() {} ; var v = 1 }
class E1: M0 { nonisolated override func go() {} }
class E2: M0 { @G override func go() {} }
class E3: M0 { nonisolated override func am() async {} }
class E4: M0 { @G override func am() async {} }
class E5: M0 { nonisolated override init() { fatalError() } }
@G class E6: M0 {}
nonisolated class E7: M0 {}
@MainActor class E8: B0 { override func go() {}; override var p: Int { 2 } }
@MainActor class E9: B0 { @MainActor override func go() {} }
class N1: NSObject { @MainActor override var description: String { "" } }
@MainActor class N2: NSObject { override var description: String { "" }; @MainActor override func isEqual(_ o: Any?) -> Bool { true } }
class N3: Formatter { @MainActor override func string(for o: Any?) -> String? { nil } }
@MainActor class N4: Thread { @MainActor override func main() {} }
@MainActor class V1 { nonisolated var n = 0; nonisolated let k = 1; nonisolated let b = Box(); nonisolated lazy var l = 1; nonisolated var c: Int { 1 }; nonisolated static var s = 1; nonisolated static let sb = Box(); nonisolated weak var w: V1? }
struct V2 { nonisolated var n = 0; nonisolated let b = Box() }
@MainActor struct V3 { nonisolated var n = 0; nonisolated var b = Box(); nonisolated let c = Box() }
actor V4 { nonisolated var n = 0; nonisolated let b = Box(); nonisolated let i = 1; @MainActor var m = 1; @MainActor let mb = Box() }
final class V5 { nonisolated var n = 0; nonisolated let b = Box() }
nonisolated var v6 = 1
nonisolated let v7 = Box()
@MainActor @G func a1() {}
@MainActor nonisolated func a2() {}
@MainActor @G class A3 {}
class A4 { @Sendable func f() {}; @Sendable init() {} }
struct A5 { @Sendable func f() {}; let b = Box() }
struct A6 { @Sendable func f() {} }
actor A7 { @Sendable func f() {}; @MainActor @Sendable func g() {} }
final class A8: Sendable { @Sendable func f() {} }
@Sendable func a9() {}
enum A10 { case x; @Sendable func f() {}; @Sendable static func g() {} }
