protocol A { func f(_ x: Int) throws -> Int?; func g(_ x: Kl) -> Kk; var h: Any { get }; func i(_ f: (Int) throws -> Void); func j() async }
class Kk {}; class Kl: Kk {}
extension A { func f(_ x: Int) throws -> Int? { nil }; func g(_ x: Kl) -> Kk { x }; var h: Any { 1 }; func i(_ f: (Int) throws -> Void) {}; func j() async {} }
struct S1: A { func f(_ x: Int) -> Int { 1 }; func g(_ x: Kk) -> Kl { Kl() }; var h: Int { 1 }; func i(_ f: (Int) -> Void) {}; func j() {} }
struct S2: A { func f(_ x: Int) -> Int { 1 }; func f(_ x: Int) -> Int? { 1 }; func g(_ x: Kl) -> Kl { x }; func g(_ x: Kl) -> Kk { x } }
struct S3: A { func f(_ x: Int?) throws -> Int? { 1 }; func g<T: Kk>(_ x: T) -> T { x } }
struct S4: A { func f(x: Int) -> Int? { 1 }; static func j() async {}; func g(_ x: Kl) -> Kk? { x } }
struct S5: A { var f: (Int) throws -> Int? { { _ in nil } }; let h: Any = 1 }
class Q { func g(_ x: Kl) -> Kk { x }; var h: Any = 1 }
class R: Q { func f(_ x: Int) -> Int? { 1 } }
class T: R, A { override func g(_ x: Kl) -> Kl { x } }
class U: T {}
protocol V { associatedtype E = Int; associatedtype F: V = Self; func a() -> E; func b(_ f: F) }
extension V { func a() -> Int { 1 }; func b(_ f: F) {} }
extension V where E == String { func a() -> String { "" } }
struct W1: V {}; struct W2: V { typealias E = String }; struct W3: V { func a() -> Bool { true } }; struct W4<E>: V { func a() -> E { fatalError() } }; struct W5: V { struct E {}; func a() -> E { E() }; typealias F = W1 }
protocol X { associatedtype E; func a(_ e: E); func a(_ e: [E]) }
struct X1: X { func a(_ e: Int) {}; func a(_ e: [Int]) {} }
struct X2: X { func a<T>(_ e: T) {}; typealias E = Int }
struct X3<T, U>: X { func a(_ e: (T, U)) {}; func a(_ e: [(T, U)]) {} }
