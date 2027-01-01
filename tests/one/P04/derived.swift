enum Grade: Int { case low = 1, high = 5 }
enum Word: String { case one, two = "zwei" }
enum Side: CaseIterable { case left, right }
enum Step: Int, CaseIterable { case first, second }
enum Text: Character { case a = "a" }
enum Outer { enum Inner: UInt8 { case x, y } }

struct Level: RawRepresentable { var rawValue: Int }
struct Mark: RawRepresentable {
    typealias RawValue = String
    var rawValue: String
    init?(rawValue: String) { self.rawValue = rawValue }
}

@globalActor actor Work { static let shared: Work = Work() }
@globalActor struct Shop {
    actor Till {}
    static let shared: Till = Till()
}
@globalActor actor Stated: GlobalActor { static let shared: Stated = Stated() }

protocol V { func v() -> Int }
struct One: V { func v() -> Int { return 1 } }
protocol Open { associatedtype T: V; func open() -> T }
struct Fixed<T>: Open { var x: T; func open() -> One { return One() } }
struct Kept<T: V>: Open { var x: T; func open() -> T { return x } }
struct Both<T: V>: Open { var x: T; func open() -> One { return One() } }
protocol Free { associatedtype U; func free() -> U }
struct Loose<U>: Free { var x: U; func free() -> U { return x } }
struct Other<U>: Free { var x: U; func free() -> Int { return 2 } }

protocol Default { associatedtype T = Int }
struct ByName<T>: Default { var x: T }
struct NoName<S>: Default { var x: S }
protocol Bound { associatedtype T: V = One }
struct Fit<T: V>: Bound { var x: T }
protocol Bare { associatedtype T }
struct OnlyName<T>: Bare { var x: T }
protocol Same: Bare where T == Int {}
struct Fixed2<T>: Same { var x: T }
protocol Given { associatedtype T; func give() -> T }
extension Given { func give() -> Int { return 4 } }
struct ByDefault<T>: Given { var x: T }
struct Aliased<T>: Bare { typealias T = String; var x: Int }

protocol P1 { associatedtype T }
extension P1 { typealias T = Int }
struct A1<T>: P1 { var x: T }
protocol P2 { associatedtype T; associatedtype W; func f() -> T; func g(_ w: W) }
struct A2<T, W>: P2 { func f() -> Int { 1 }; func g(_ w: W) {} }
struct A3<T, W>: P2 { func f() -> W { fatalError() }; func g(_ w: T) {} }
protocol P3 { associatedtype T; func f() -> T; func g() -> T }
extension P3 { func g() -> String { "" } }
struct A4<T>: P3 { func f() -> String { "" } }
protocol P4 { associatedtype T: V; func f() -> T }
struct A5: P4 { func f() -> One { One() }; func f() -> Int { 1 } }
struct A6<T>: P4 { func f() -> One { One() }; func f() -> T { fatalError() } }
protocol P5: P3 { associatedtype T = Bool }
struct A8<T>: P5 { func f() -> T { fatalError() }; func g() -> T { fatalError() } }
class Base<T>: P1 {}
class Sub<U>: Base<U> {}
struct Around<T> { struct In: P2 { typealias W = T; func f() -> Int { 1 }; func g(_ w: T) {} }; struct Name: P5 { func f() -> T { fatalError() }; func g() -> T { fatalError() } }; struct Bare: P0 {} }
protocol P0 { associatedtype T }
enum R1: Int { case a; var rawValue: Int { 3 }; init?(rawValue: Int) { nil } }
enum R2: Int { case a; typealias RawValue = Int }
typealias N = Int
enum R3: N { case a }
enum R5: Equatable, RawRepresentable { case a; init?(rawValue: String) { nil }; var rawValue: String { "" } }
struct Lit: ExpressibleByIntegerLiteral, Equatable { var v: Int; init(integerLiteral value: Int) { v = value } }
enum R6: Lit { case a = 1 }
@globalActor enum Ga { case a; actor X {}; static let shared: X = X() }
@globalActor enum Gb { actor X {}; static let shared: X = X() }
@globalActor final class Gc { actor X {}; static let shared: X = X() }
@globalActor struct Gd { actor X {}; typealias ActorType = X; static var shared: X { X() } }
@globalActor actor Ge {}
extension Ge { static let shared: Ge = Ge() }
enum R4: Double, V { case a = 1.5; func v() -> Int { 1 } }
@globalActor actor Gf { static let shared: Gf = Gf() }
extension Gf: GlobalActor {}
@globalActor actor Gg: Free { static let shared: Gg = Gg(); nonisolated func free() -> Int { 1 } }

protocol PW { associatedtype W }
protocol PA {}
extension PA { typealias T = Bool }
struct T {}
struct N1: PA, PW { typealias W = T }
struct N2<T> { struct In: PA, PW { typealias W = T } }
class N3: P0 { typealias T = Int }
class N4: N3, PW { typealias W = T }
struct N6: P1 { typealias T = String; struct In: PW { typealias W = T } }
struct N7: P3, PW { func f() -> Int { 1 }; func g() -> Int { 1 }; typealias W = T }
enum N9<RawValue> { enum R: Int, PW { case a; typealias W = RawValue } }
struct N14: P6, PW { func f() -> Int { 1 }; typealias W = Q; struct In: PW { typealias W = Q } }
protocol P6 { associatedtype Q; func f() -> Q }
struct J<Element> { struct Iterator: IteratorProtocol { var e: [Element]; mutating func next() -> Element? { nil } } }
