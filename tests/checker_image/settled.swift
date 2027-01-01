enum Side { case left, right }
enum Level: Int { case low, high }
var hasher = Hasher()
Side.left.hash(into: &hasher)
Level.low.hash(into: &hasher)
let ofSide = Side.left.hashValue, ofLevel = Level.high.hashValue
struct Pair<A, B> {
    static func * <C>(a: Pair, b: Pair<B, C>) -> Pair<A, C> { Pair<A, C>() }
    static func / (a: Pair, b: Pair) -> Pair { a }
}
let joined = Pair<Int, String>() * Pair<String, Bool>()
let halved = Pair<Int, String>() / Pair<Int, String>()
struct Grid<let Rows: Int, let Cols: Int> {
    static func * <let Other: Int>(a: Grid, b: Grid<Cols, Other>) -> Grid<Rows, Other> { Grid<Rows, Other>() }
}
let square = Grid<2, 3>() * Grid<3, 2>()
let add: (inout Int, Int) -> Void = (+=)
let product = [1, 2, 3].reduce(into: 1, *=)
struct Unit { static let metre = Unit(), yard = Unit() }
struct Amount<U> { init(_ n: Int, unit: U) {} }
let amounts = [Amount(1, unit: Unit.yard), Amount(1, unit: .metre)]
struct Table<T> { var rows: [T]; var extra: [String: T] }
let table = Table(rows: [Float](), extra: ["z": -.infinity, "y": .pi])
var lanes = SIMD4<Float>(1, 2, 3, 4)
lanes -= SIMD4(repeating: 0.5)
struct Near { var n: Int; static func ~= (p: Near, v: Int) -> Bool { p.n / 10 == v / 10 } }
switch 33 { case Near(n: 30): print("near"); default: print("far") }
enum Failure: Error { case once }
func attempt(_ again: (any Error) -> Bool) {
    do { throw Failure.once } catch where again(error) { print(error) } catch { print(error) }
}
