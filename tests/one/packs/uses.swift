// ---- give
func give<each T>(_ t: repeat each T) -> (repeat each T) { (repeat each t) }
func givePair(_ n: Int) -> (Int, String) { give(n, "a") }
func giveOne(_ n: Int) -> Int { give(n) }
func giveNone() { give() }
func giveClass(_ n: Int) -> (Counted, [Int], Counted) { give(Counted(n), [n], Counted(n + 1)) }
// ---- forward
func inner<each T>(_ t: repeat each T) -> (repeat each T) { (repeat each t) }
func forward<each T>(_ t: repeat each T) -> (repeat each T) { inner(repeat each t) }
func forwardMixed<each T>(_ t: repeat each T) -> (Int, repeat each T, String) { inner(1, repeat each t, "end") }
// ---- effects
func sum<each T: BinaryInteger>(_ t: repeat each T) -> Int { var n = 0; repeat n += Int(each t); return n }
func sums(_ a: Int8, _ b: UInt16) -> [Int] { [sum(), sum(a), sum(a, b, 7)] }
// ---- witness
func goAll<each T: Goes>(_ t: repeat each T) -> [Int] { var all: [Int] = []; repeat all.append((each t).go()); return all }
func goSome() -> [Int] { goAll(A(n: 4), B(s: "four"), Counted(4)) }
// ---- tuples
func grow<each T>(_ n: Int, _ t: repeat each T) -> (Int, repeat each T) { (n, repeat each t) }
func ofTuple<each T>(_ t: (repeat each T)) -> (repeat each T, Bool) { (repeat each t, true) }
// ---- metatypes
func names<each T>(_ t: repeat (each T).Type) -> [String] { var a: [String] = []; repeat a.append("\(each t)"); return a }
func someNames() -> [String] { names(Int.self, [String].self, Counted.self) }
// ---- inherited
func equal<each T: Equatable>(_ a: (repeat each T), _ b: (repeat each T)) -> [Bool] {
    var same: [Bool] = []
    repeat same.append((each a) == (each b))
    return same
}
func equals(_ n: Int) -> [[Bool]] { [equal((n, "a"), (1, "a")), equal((n, 2.5), (1, 2.5)), equal(n, 1), equal((), ())] }
// ---- autoclosure
func allEqual<each T: Equatable>(_ a: repeat each T, to b: repeat each T) -> Bool {
    var same = true
    repeat same = same && (each a) == (each b)
    return same
}
func allEquals(_ n: Int) -> [Bool] { [allEqual(n, "a", to: 1, "a"), allEqual(n, to: 2)] }
// ---- clauses
func hashed<each T>(_ t: repeat each T) -> Int where repeat each T: Hashable { var n = 0; repeat (_ = each t, n += 1); return n }
func called<each T: Named>(_ t: repeat each T) -> (repeat (each T).Name) { (repeat (each t).name) }
func calls() -> (Int, String, Int) { let (a, b) = called(Cat(name: "Tom"), Dog(name: 7)); return (hashed(1, "a"), a, b) }
// ---- overloads
func pick<T>(_ t: T) -> Int { 1 }
func pick<each T>(_ t: repeat each T) -> Int { 2 }
func picks() -> [Int] { [pick(1), pick(1, 2), pick()] }
// ---- two
func zip<each A, each B>(_ a: repeat each A, with b: repeat each B) -> (repeat (each A, each B)) { (repeat (each a, each b)) }
func zips(_ n: Int) -> ((Int, String), (Bool, Double)) { zip(n, true, with: "x", 2.5) }
// ---- optional
func whole<each T>(_ t: repeat (each T)?) -> Int { var n = 0; repeat n += (each t) == nil ? 1 : 10; return n }
func wholes(_ s: String?) -> [Int] { [whole(1, s), whole(s, s, s)] }
// ---- closure
func apply<each T, R>(_ t: repeat each T, then: (repeat each T) -> R) -> R { then(repeat each t) }
func applies(_ n: Int) -> Int { apply(n, "bcd", Counted(5), then: { $0 + $1.count + $2.n }) }
// ---- generic
struct Many<each V> {
    var v: (repeat each V)
    init(_ v: repeat each V) { self.v = (repeat each v) }
    func all() -> (repeat each V) { (repeat each v) }
    func with<each U>(_ u: repeat each U) -> Many<repeat each V, repeat each U> { Many<repeat each V, repeat each U>(repeat each v, repeat each u) }
}
func many(_ n: Int) -> (Int, String, Counted) {
    let some = Many(n, "m"), more = some.with(Counted(1))
    return more.all()
}
// ---- wrapped
func boxed<each T>(_ t: repeat each T) -> (repeat [each T]) { (repeat [each t]) }
func boxes(_ n: Int) -> ([Int], [String]) { boxed(n, "c") }
// ---- getters
func getters<each T>(_ t: repeat each T) -> [() -> Any] { var a: [() -> Any] = []; repeat a.append({ each t }); return a }
func got(_ n: Int) -> [() -> Any] { getters(n, "g", Counted(n), [n]) }
func later(_ n: Int) -> [() -> Any] { getters(Counted(n), n) }
// ---- nested
func described<each T: CustomStringConvertible>(_ t: repeat each T) -> [() -> String] {
    var a: [() -> String] = []
    repeat a.append({ let x = each t; let y = [x, x]; return y.reduce("") { $0 + $1.description + (each t).description } })
    return a
}
func nested(_ n: Int) -> [String] { callAll(described(n, "x", 2.5)) }
// ---- kept
func keep<each T>(_ t: repeat each T) -> () -> [Any] { { var a: [Any] = []; repeat a.append(each t); return a } }
func keepBoth<each T>(_ t: repeat each T) -> [() -> String] { var a: [() -> String] = []; repeat a.append({ "\(each t) of \((repeat each t))" }); return a }
func kept(_ n: Int) -> () -> [Any] { keep(n, Counted(n), "k") }
func keptNone() -> () -> [Any] { keep() }
func keptBoth(_ n: Int) -> [() -> String] { keepBoth(n, "b") }
// ---- local
func total<each T: Goes>(_ t: repeat each T) -> [Int] {
    func all() -> [Int] { var n: [Int] = []; repeat n.append((each t).go()); return n }
    let twice = { () -> [Int] in all() + all() }
    return all() + twice()
}
func totals() -> [Int] { total(A(n: 4), Counted(5)) }
// ---- mapped
func run<A, B>(_ a: A, _ f: (A) throws -> B) rethrows -> B { try f(a) }
func mapped<each T>(_ t: repeat each T) -> (repeat (each T, Int)) { (repeat run([each t]) { ($0[0], $0.count) }) }
func maps(_ n: Int) -> ((Int, Int), (Counted, Int)) { mapped(n, Counted(n)) }
func sizes<each T>(_ t: repeat each T) -> Int { var n = 0; repeat n += [each t].reduce(0) { $0 + "\($1)\(each t)".count }; return n }
