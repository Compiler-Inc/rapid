class Own { var n = 1; class In {} ; static let s = 2 }
struct Gen<T> { var t: T; init(_ t: T) { self.t = t } }
enum E { case a, b(Int) }
protocol P { associatedtype A }
typealias Al = [Own]
let count = 3
func twice(_ n: Int) -> Int { n * 2 }
func twice(_ n: String) -> String { n + n }
func print(_ s: String) { Swift.print("own", s) }
@MainActor func test(count: String) {
    let a = Whole.count + 1
    let b = Whole.twice(a), c = Whole.twice("x")
    let d = Whole.Own.self, e = Whole.Gen<Int>.self, f = Whole.Gen(2), g = Whole.E.b(1), h: Whole.E = .a
    let i: Whole.Own.In = Whole.Own.In(), j: Whole.Gen<Whole.Own> = .init(Whole.Own()), k: Whole.Al = [], l = Whole.Own.s
    Whole.print(c)
    Swift.print(b, d, e, f, g, h, type(of: i), j.t.n, k, l)
    let ff: (Int) -> Int = Whole.twice
    Swift.print(ff(2))
}
extension Whole.Own: Whole.P { typealias A = Int }
func q<T: Whole.P>(_ t: T) where T.A == Swift.Int {}
let own = Whole.twice(2), text = Whole.twice("x"), kind = Whole.E.b(1), made = Whole.Gen("x"), least = Swift.min(1, 2)
func min(_ a: Int, _ b: Int) -> String { "" }
