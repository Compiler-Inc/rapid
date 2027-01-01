struct Oa: Equatable { var x: Any }
struct Ob { static func == (a: Oa, b: Ob) -> Bool { true } }
func == (a: Oa, b: Oa) -> Bool { false }
infix operator <+>
protocol Ops { static func <+> (a: Self, b: Self) -> Self; static prefix func - (a: Self) -> Self; static func += (a: inout Self, b: Self) }
struct Oc: Ops { static func += (a: inout Oc, b: Oc) {} }
func <+> (a: Oc, b: Oc) -> Oc { a }
func <+> <T: Ops>(a: T, b: T) -> T { a }
prefix func - (a: Oc) -> Oc { a }
struct Od: Ops { static func += (a: inout Od, b: Od) {}; static prefix func - (a: Od) -> Od { a } }
extension Ops { static func <+> (a: Self, b: Self) -> Self { a }; static prefix func - (a: Self) -> Self { a } }
struct Oe: Ops { static func += (a: inout Oe, b: Oe) {}; static func <+> <T>(a: Oe, b: T) -> Oe { a } }
protocol La { func a(); func b(_ x: Int); var c: Int { get }; associatedtype T; func d(_ t: T) -> [T] }
protocol Lb: La { func e() }
protocol Lc: La { func e2() }
extension La { func a() {} ; func b(_ x: Int) {} }
extension Lb { func a() {}; var c: Int { 1 } }
extension Lc { func b(_ x: Int) {} }
extension La where T == Int { func a() {} }
extension Lb where T == Int { func b(_ x: Int) {} }
struct Ma: Lb { func d(_ t: Int) -> [Int] { [] }; func e() {} }
struct Mb: Lb, Lc { func d(_ t: String) -> [String] { [] }; func e() {}; func e2() {} }
struct Mc<T>: Lb { func d(_ t: T) -> [T] { [] }; func e() {} }
class Md<X>: Lb { func d(_ t: X) -> [X] { [] }; func e() {}; func a() {} }
class Me: Md<Int>, Lc { override func a() {}; func e2() {}; var c = 1 }
extension Mc { func a() {}; func b<Q>(_ x: Q) {} }
protocol Na { associatedtype E; associatedtype F: Sequence where F.Element == E; func f() -> F; mutating func n() -> E? }
struct Nb: Na { func f() -> [String] { [] }; func n() -> String? { nil } }
struct Nc<Z>: Na { func f() -> AnySequence<Z> { fatalError() }; mutating func n() -> Z? { nil } }
protocol Qa { var s: Int { get set }; static var t: Int { get set }; subscript(i: Int) -> Int { get set }; init(); init(x: Int) throws; func v(_ x: Int...); func i(_ x: inout Int); func u() }
struct Qb: Qa { var s = 1; static var t = 1; subscript(i: Int) -> Int { get { 1 } set {} }; init() {}; init(x: Int) {}; func v(_ x: Int...) {}; func i(_ x: inout Int) {}; func u() {} ; func u() -> Int { 1 }; func u(_ x: Int = 1) {} }
final class Qc: Qa { var s = 1; static var t = 1; subscript(i: Int) -> Int { get { 1 } set {} }; init() {}; init(x: Int) throws {}; func v(_ x: Int...) {}; func i(_ x: inout Int) {}; func u() {} }
