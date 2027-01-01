struct Pair<A: Sendable, B: Sendable>: Sendable {
    var a: A
    var b: B
    init(_ a: A, _ b: B) { self.a = a; self.b = b }
    func turned() -> Pair<B, A> { Pair<B, A>(b, a) }
    var same: Pair { let p: Pair = self; return p }
}
typealias Named<T: Sendable> = Pair<String, T>

func showLocals(_ any: Any, _ list: [Int]) {
    let s: Set = [1, 2, 2]
    let a: Array = ["x"]
    var d: Dictionary = [1: "a"]
    d[2] = "b"
    let p: Pair = Pair(1, "z")
    let q: Named = Named("n", 2.5)
    let l: Set = Set(list)
    print(s.count, a, d.count, type(of: p), type(of: q), l.count)
    let m = list as Array, c = [1, 2, 2] as Set, k = ["k": 1] as Dictionary
    print(type(of: m), type(of: c), type(of: k))
    print(p.turned().a, p.same.b)
    let f: (Set<Int>) -> Int = { (m: Set) in m.count + list.count }
    print(f([1, 2]))
    print(Set(list) == [3, 4] as Set)
}
