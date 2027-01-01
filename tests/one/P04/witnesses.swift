protocol Q {}
protocol P { associatedtype T = Int; func f(); func g(_ t: T); var v: Int { get } }
extension P { func f() {} ; var v: Int { 1 } }
extension P where T == String { func f() {} }
extension P where Self: Q { var v: Int { 2 } }
struct A1: P { func g(_ t: Int) {} }
struct A2: P { func g(_ t: String) {} }
struct A3: P, Q { func g(_ t: Double) {} }
struct A4: P { func f() {}; func g(_ t: Int) {}; var v = 3 }
struct A5<X>: P { func g(_ t: X) {} }
extension A5 where X == Int { func f() {} }
protocol PP: P { func h() }
extension PP { func f() {}; func h() {} }
struct A6: PP { func g(_ t: Int) {} }
protocol R { init?(a: Int); func th() throws; func asy() async throws; static func mk(_ x: Int) -> Self; static var on: Self { get }; var ga: Int { get async throws }; func cl(_ f: (Int) -> Void); subscript(i: Int) -> Int { get }; mutating func mu(); func lab(x y: Int); static func == (a: Self, b: Self) -> Bool }
struct B1: R { init(a: Int) {}; func th() {}; func asy() {}; static func mk(_ x: Int) -> B1 { B1(a: 1) }; static let on = B1(a: 1); var ga: Int { 1 }; func cl(_ f: (Int) -> Void) {}; subscript(i: Int) -> Int { 1 }; func mu() {}; func lab(x z: Int) {} }
func == (a: B1, b: B1) -> Bool { true }
enum B2: R { case mk(Int), on; init?(a: Int) { nil }; func th() throws {}; func asy() async throws {}; func asy() {}; var ga: Int { get async { 1 } }; func cl(_ f: (Int) -> Void) {}; func cl<T>(_ f: (T) -> Void) {}; subscript<T>(i: T) -> T { i }; func mu() {}; func lab(x: Int, y: Int = 1) {}; func lab(x: Int) {}; static func == (a: B2, b: B2) -> Bool { true } }
protocol G1 { func g<T>(_ t: T) -> T; func h(_ x: Int); func k<T: Q>(_ t: T) }
struct C1: G1 { func g<T>(_ t: T) -> T { t }; func h(_ x: Int) {}; func h<T>(_ x: T) {}; func k<T>(_ t: T) {} }
struct C2: G1 { func g<U>(_ t: U) -> U { t }; func h<T>(_ x: T) {}; func k<T: Q>(_ t: T) {}; func k<T>(_ t: T) {} }
class Sup { func s1() {}; static func s2() {}; var s3 = 1; required init(z: Int) {} ; func s4() -> Self { self } }
protocol S { func s1(); static func s2(); var s3: Int { get }; init(z: Int); func s4() -> Self }
class Sub: Sup, S {}
class Sub2: Sub { override func s1() {} }
class Sub3: Sup {}
extension Sub3: S { func s1b() {} }
protocol Sq { associatedtype It: IteratorProtocol; func mk() -> It }
extension Sq where It == Self { func mk() -> Self { self } }
struct D9: Sq, IteratorProtocol { mutating func next() -> Int? { nil } }
protocol Def { associatedtype A: Hashable; associatedtype B = A; associatedtype C: Q = Dq; func fa() -> A; func fb(_ b: B, _ c: [A: Int]) -> C }
struct Dq: Q {}
struct F1: Def { func fa() -> Int { 1 }; func fb(_ b: Int, _ c: [Int: Int]) -> Dq { Dq() } }
protocol Fix: Def where A == Int, B == String { }
struct F2: Fix { func fa() -> Int { 1 }; func fb(_ b: String, _ c: [Int: Int]) -> Dq { Dq() } }
protocol Imp { func i1(); func i2() }
struct I1: Imp { @_implements(Imp, i1()) func foo() {}; func i2() {}; @available(*, unavailable) func i2(_ x: Int = 1) {} }
protocol Iu { var w: Int? { get } }
struct U1: Iu { var w: Int? = 1 }
struct D6<T>: IteratorProtocol { mutating func next() -> T? { nil } }
protocol Sr { associatedtype Element where Element == Iterator.Element; associatedtype Iterator: IteratorProtocol; func makeIterator() -> Iterator }
struct D5<Element> { var x: Element }
extension D5: Sr { func makeIterator() -> D6<Element> { fatalError() } }
struct F4: Def { struct A: Hashable { var hashValue: Int { 0 }; static func == (a: A, b: A) -> Bool { true }; func hash(into h: inout Hasher) {} }; func fa() -> A { A() }; func fb(_ b: A, _ c: [A: Int]) -> Dq { Dq() } }
class Se { func a() -> Self { self }; func b() -> Self? { self }; required init() {} }
protocol Sf { func a() -> Self; func b() -> Self?; init() }
final class Sg: Se, Sf {}
class Sh<T>: Se {}
extension Sh: Sf {}
