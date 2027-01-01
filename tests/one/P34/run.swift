// Uses every kind of record at run time: casts, generic code, associated types, tables that the runtime fills in.
protocol P { func p() -> Int }
protocol Q: P { func q() -> Int; var v: Int { get set } }
protocol A { associatedtype T; func make() -> T }
protocol AP { associatedtype T: P; func make() -> T }
protocol C: AnyObject { func c() -> Int }
protocol Loads { func load() async throws -> Int; init(); var now: Int { get async } }
protocol Marked { func mark() -> Int }
protocol Told: CustomStringConvertible { func tell() -> String }
private protocol Mine { func m() -> Int }
struct S: Q { var v: Int; func p() -> Int { v + 1 }; func q() -> Int { v + 2 } }
enum E: P { case a, b(Int); func p() -> Int { if case .b(let n) = self { return n }; return 3 } }
enum Tag: P { case x, y; func p() -> Int { self == .x ? 9 : 10 } }
final class K: P, C { func p() -> Int { 4 }; func c() -> Int { 40 } }
class Base: P { func p() -> Int { 5 } }
class Sub: Base, C { override func p() -> Int { 6 }; func c() -> Int { 60 } }
struct Makes: A { func make() -> [Int] { [1, 2] } }
struct MakesP: AP { func make() -> S { S(v: 70) } }
struct Loader: Loads { init() {}; func load() async throws -> Int { 11 }; var now: Int { get async { 12 } } }
extension S: Mine { func m() -> Int { 13 } }
extension Int: Marked { func mark() -> Int { self * 2 } }
struct Teller: Told { var description: String { "teller" }; func tell() -> String { "told" } }
struct Failure: Error { var code: Int }
struct Named: Identifiable { let id: Int }
struct Same { var x: Int }
extension Same: Equatable { static func == (a: Same, b: Same) -> Bool { a.x == b.x } }
struct Counter { var left: Int }
extension Counter: IteratorProtocol { mutating func next() -> Int? { left -= 1; return left < 0 ? nil : left } }

@inline(never) func hide<T>(_ x: T) -> Any { x }
@inline(never) func callP<T: P>(_ x: T) -> Int { x.p() }
@inline(never) func callQ<T: Q>(_ x: inout T) -> Int { x.v += 100; return callP(x) + x.q() }
@inline(never) func made<T: A>(_ x: T) -> String { "\(T.T.self) \(x.make())" }
@inline(never) func madeP<T: AP>(_ x: T) -> Int { callP(x.make()) }
@inline(never) func loaded<T: Loads>(_: T.Type) async throws -> Int { let x = T(); return try await x.load() + x.now }
@inline(never) func shown<T: Told>(_ x: T) -> String { "\(x) " + x.tell() + " " + described(x) }
@inline(never) func described<T: CustomStringConvertible>(_ x: T) -> String { x.description }
@inline(never) func key<T: Identifiable>(_ x: T) -> Bool { Set([x.id]).contains(x.id) }
@inline(never) func equal<T: Equatable>(_ a: T, _ b: T) -> Bool { a == b && !(a != b) }
@inline(never) func rest<T: IteratorProtocol>(_ x: T) -> [T.Element] { var x = x, all: [T.Element] = []; while let n = x.next() { all.append(n) }; return all }

@main struct Main {
    static func main() async {
        var s = S(v: 1)
        print(callP(s), callQ(&s), s.v)
        for x in [hide(s), hide(E.b(8)), hide(E.a), hide(Tag.y), hide(K()), hide(Base()), hide(Sub()), hide(21), hide("no"), hide(Teller())] {
            print((x as? any P)?.p() ?? -1, (x as? any Q)?.q() ?? -1, (x as? any C)?.c() ?? -1, (x as? any Mine)?.m() ?? -1,
                  (x as? any Marked)?.mark() ?? -1, (x as? any Told)?.tell() ?? "-", (x as? any CustomStringConvertible)?.description ?? "-")
        }
        print(made(Makes()), madeP(MakesP()), shown(Teller()), key(Named(id: 5)), equal(Same(x: 1), Same(x: 1)), equal(Same(x: 1), Same(x: 2)))
        print(rest(Counter(left: 3)), Set([Tag.x, .y, .x]).count, equal(Tag.x, .y), (hide(Tag.x) as? AnyHashable) == AnyHashable(Tag.x))
        do { throw Failure(code: 77) } catch let f as Failure { print(f.code) } catch { print("lost") }
        print((hide(Failure(code: 1)) as? any Error) != nil, _typeName((any P).self), _typeName((any Told).self), (any Q).self, (any Mine).self)
        print((try? await loaded(Loader.self)) ?? -1)
    }
}
