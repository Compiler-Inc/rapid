protocol P { associatedtype T; func a() -> T; func b(_ t: T); var c: T? { get } }
extension P { func b(_ t: T) {}; var c: T? { nil } }
struct S3: P { func a() -> (Int, String) { (1, "") }; func b(_ t: (Int, String)) {} }
struct S4: P { func a() -> (Int) -> Void { { _ in } }; func b(_ t: (Int) -> Void) {} }
struct S5: P { func a() -> [String: [Int?]] { [:] } ; var c: [String: [Int?]]? { nil } }
struct S6: P { let c: Int?; func a() -> Int { 1 } }
struct S7: P { static let c = 1; func a() -> Any { 1 }; func b(_ t: Any) {} }
struct S8: P { func a() -> S8.Type { S8.self } }
struct S9 { struct N { struct M: P { func a() -> N { N() } } } }
class Base { typealias T = Int; func a() -> Int { 1 }; required init() {} }
class Sub: Base, P { func b(_ t: Int) {} }
class Sub2: Sub { override func a() -> Int { 2 } }
enum En: P { case x; func a() -> En { .x } }
protocol F { static func make(_ x: Int) -> Self; static var zero: Self { get }; init?(s: String) }
enum Eo: F { case make(Int), zero; init(s: String) { self = .zero } }
class Fc: F { class func make(_ x: Int) -> Self { fatalError() }; static var zero: Self { fatalError() }; required init(s: String) {} }
protocol R { subscript(i: Int) -> Int { get }; mutating func m(); var p: Int { get set } }
struct R1: R { subscript(i: Int) -> Int { get { i } set {} }; func m() {}; var p: Int { get { 1 } nonmutating set {} } }
struct R2: R { subscript(i: Int, j: Int...) -> Int { 1 }; subscript(i: Int) -> Int { 2 }; mutating func m() {}; var p = 1 }
