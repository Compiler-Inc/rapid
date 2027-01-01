// Conformances whose tables are complete in the object.
protocol P { func p() -> Int }
protocol Q: P { func q() -> Int; var v: Int { get set } }
protocol A { associatedtype T; func make() -> T }
protocol AP { associatedtype T: P; func make() -> T }
protocol C: AnyObject { func c() }
protocol Loads { func load() async throws -> Int; init(); var now: Int { get async } }
public protocol Open { func o() }
struct S: Q { var v: Int; func p() -> Int { 1 }; func q() -> Int { 2 } }
enum E: P { case a, b(Int); func p() -> Int { 3 } }
final class K: P, C { func p() -> Int { 4 }; func c() {} }
class Base: P { func p() -> Int { 5 } }
class Sub: Base, C { func c() {} }
struct Makes: A { func make() -> [Int] { [] } }
struct MakesP: AP { func make() -> S { S(v: 1) } }
struct Loader: Loads { init() {}; func load() async throws -> Int { 1 }; var now: Int { get async { 2 } } }
public struct Shown: Open, P { public func o() {}; func p() -> Int { 6 } }
private struct Own: P { func p() -> Int { 7 } }
private protocol Mine { func m() }
extension S: Mine { func m() {} }
struct Later {}
extension Later: Q { var v: Int { get { 1 } set {} }; func p() -> Int { 1 }; func q() -> Int { 2 } }
struct Outer { struct In: P { func p() -> Int { 8 } }; enum Tag: P { case x; func p() -> Int { 9 } } }
extension P { func helped() -> Int { p() } }
protocol Helped { func helped() -> Int }
struct Uses: P, Helped { func p() -> Int { 1 } }
