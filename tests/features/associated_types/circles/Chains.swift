protocol Named { var name: String { get } }
protocol Other { associatedtype A: Other; var a: A { get } }
protocol Chain { associatedtype Next: Chain; var next: Next { get } }
protocol Short: Chain where Next == End { var length: Int { get } }
extension Short { var next: End { End() } }
/// Conforms to more than the protocol that names it speaks of.
struct End: Chain, Other, Named {
    var next: End { self }
    var a: End { self }
    var name: String { "end" }
}
struct Link: Short { var length: Int { 4 } }
protocol Deep: Short, Named, Other {}
struct Knot: Deep {
    var length: Int { 5 }
    var a: End { End() }
    var name: String { "knot" }
}
func steps<C: Chain>(_ chain: C, _ limit: Int) -> Int { limit == 0 ? 0 : 1 + steps(chain.next, limit - 1) }
func size<S: Short>(_ short: S) -> String { "\(short.length) \(short.next.name)" }
func about<D: Deep>(_ deep: D) -> String { "\(size(deep)) \(type(of: deep.a)) \((deep as any Named).name)" }
