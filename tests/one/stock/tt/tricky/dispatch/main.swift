class D { var level = 1 { willSet { print(newValue) } didSet { print(oldValue, level) } }
    var plain = 0 { didSet { print("x") } }
    required init(id: Int) { level = id }
    func clone() -> Self { type(of: self).init(id: 2) }
    func same() -> Self { self }
    func twice() -> Self { same().same() }
}
class E: D { override var level: Int { didSet { print("e") } } }
struct F { var a = 1, b = 2
    mutating func next() { (a, b) = (b, a + b) }
    func root(_ x: Double) -> Double { x.squareRoot() }
}
actor K { let n: Int; init(n: Int) { self.n = n }; init(m: Int) async { n = m }; var v = 3; func w() -> Int { v } }
func far(_ i: Int) async -> Int { i }
@MainActor func go() async -> Int { let k = K(n: 1), l = await K(m: 2); let v = await k.v; return await far(k.n) + l.w() + v }
var f = F(); f.next()
let e = E(id: 3); e.level = 4; e.plain = 5
print(e.clone().twice().level, f.a, await go())
