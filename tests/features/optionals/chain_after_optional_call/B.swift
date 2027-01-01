struct R { var n = 4; var f: ((Int) -> R)?; var o: R1? { R1() } ; func g() -> Int { n }; var m: ((Int) -> R?)? }
struct R1 { var k: ((Int) -> [Int])? = { [$0, 2] }; var c: ((Int) -> ((Int) -> R))? = { a in { R(n: a + $0) } } }
func b(_ r: R) -> Int? { r.f?(2).n }
func c(_ r: R) -> Int? { r.o?.k?(3).count }
func d(_ r: R) -> String { "\(r.f?(1).g() as Any) \(r.o?.k?(5).first?.description as Any) \(r.o?.k?(6)[0] as Any)" }
func e(_ r: R) -> String { "\(r.m?(3)?.n as Any) \(r.m?(-1)?.g() as Any) \(r.m?(3)! as Any) \((r.m?(-1)) == nil)" }
func h(_ f: ((Int) -> R)?) -> [Int?] { [f?(5).n, f?(6).g(), f?(7).o?.k?(1).count] }
func i(_ r: R) -> Int { if let x = r.f?(8).n { return x }; return r.m?(9).map { $0.n } ?? -1 }
func j(_ r: R) -> R1? { r.f?(1).o }
final class Box { var v = 1; var t: Box? }
func k(_ f: (() -> Box)?) { f?().v = 5; f?().t?.v += 2; f?().v += 1 }
func l(_ f: (() throws -> Box)?) rethrows -> Int? { try f?().v }
func m(_ f: (() async -> Box)?) async -> Int? { await f?().v }
