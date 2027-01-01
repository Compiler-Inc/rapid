protocol P { associatedtype A; func f(_ x: A) -> Int; mutating func m(); var v: Int { get set }; static func s() -> Self; init(_ i: Int)
  func g<T: Equatable>(_ t: T) -> A?; func dflt() -> Int }
extension P { func dflt() -> Int { 1 } }
struct S: P { var v: Int; func f(_ x: String) -> Int { 1 }; mutating func m() { v = 1 }; static func s() -> S { S(1) }; init(_ i: Int) { v = i }; func g<T: Equatable>(_ t: T) -> String? { nil } }
class C: P { var v: Int = 0; func f(_ x: Int) -> Int { 1 }; func m() {}; static func s() -> Self { fatalError() }; required init(_ i: Int) {}; func g<T: Equatable>(_ t: T) -> Int? { nil } }
struct G<E>: P { var v: Int { get { 0 } nonmutating set {} }; func f(_ x: E) -> Int { 1 }; mutating func m() {}; static func s() -> G<E> { G(1) }; init(_ i: Int) {}; func g<T: Equatable>(_ t: T) -> E? { nil } }
protocol Q { func t() throws -> Int; func a() async -> Int; func h(_ f: (Int) -> Int) -> Int; init?(q: Int); static func mk(_ x: Int) -> Self; static var one: Self { get }; subscript(_ i: Int) -> Int { get } }
enum En: Q { case mk(Int); case one; func t() -> Int { 1 }; func a() -> Int { 2 }; func h(_ f: (Int) -> Int) -> Int { 1 }; init(q: Int) { self = .one }; subscript(_ i: Int) -> Int { i } }
@MainActor class MC: R { func a() async -> Int { 1 }; func b() -> Int { 2 } }
protocol R { func a() async -> Int; func b() async -> Int }
protocol W { associatedtype T; func w(_ f: (T) -> T) -> (T, Int) }
struct WI: W { func w(_ f: (Int) -> Int) -> (Int, Int) { (1, 2) } }
class Base<T> { func o(_ x: T) -> T { x }; func p() -> Base<T> { self }; func q(_ x: Base<T>) -> Int? { 1 }; func r() throws -> T { fatalError() } }
class Der: Base<Int> { override func o(_ x: Int) -> Int { x }; override func p() -> Der { self }; override func q(_ x: Base<Int>) -> Int { 1 }; override func r() -> Int { 1 } }
