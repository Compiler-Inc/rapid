class Thing { func line() -> String { "" } }
protocol Priced { var price: Int { get } }
final class Book: Thing, Priced { let price = 2 }
final class Other: Priced { let price = 3 }
func receipt<T: Thing & Priced>(_ x: T) -> Int { x.price }
func plain<T: Thing>(_ x: T) -> Thing { x }
func bad<T: Priced>(_ x: T) -> Thing { x }
func worse<T: Priced>(_ x: T) -> String { x.line() }
func pass<T: Priced>(_ x: T) -> Thing { plain(x) }
_ = receipt(Other())
_ = plain(Other())
_ = receipt(Thing())
let up: Thing = Other() as any Priced
struct Pair<A, B> { init(_ a: A, _ b: B) {} }
func put<A, B>(_ p: Pair<A, B>, _ a: A, _ b: B) {}
put(Pair(1.5, nil as String?), 4, 3)
struct Choice<A, B, Tag> { var a: A; var b: B }
extension Choice where Tag == A { func select() -> Int { 1 } }
extension Choice where Tag == B { func select() -> Int { 2 } }
func unrelated<T, U>(_ a: T, _ b: U) -> Int { Choice(a: a, b: b).select() }
func separate(_ a: Int, _ b: String) -> Int { Choice(a: a, b: b).select() }
func same(_ a: Int) -> Int { Choice(a: a, b: a).select() }
struct Routed<X, Y> {
    init(_ x: X) {}
    init(_ x: (X, Y)) {}
    func end(_ arg: Y) {}
}
Routed((1, "x")).end("also a string")
