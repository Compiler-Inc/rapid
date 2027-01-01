import Lib
struct Sq: Shape { var name = "sq"; let s: Double; func area() -> Double { s * s }; func unit() -> Int { 5 } }
struct Dot: Shape { var name = "dot"; func unit() -> String { "u" } }
struct Q: Plain { var v: Int; func p() -> Int { v } }
func each<S: Shape>(_ s: S) -> String { var t = s; t.name += "!"; return t.name + " \(t.area())" }
func go() { print(report(Sq(s: 3)), report(Dot()), each(Sq(s: 2)), each(Dot()))
  let ps: [any Plain] = [Known(), Q(v: 9)]; print(ps.map { $0.p() }, any(Q(v: 1))) }
go()
