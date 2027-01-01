struct V { var a: Int; init?(a: Int) { if a < 0 { return nil }; self.a = a }; init?(b: Int) { self.init(a: b) } }
class P { var a = 1; init?(x: Int) { guard x > 0 else { return nil }; a = x }; convenience init?(y: Int) { self.init(x: y) } }
enum N { case one, two; init?(_ s: String) { switch s { case "1": self = .one; case "2": self = .two; default: return nil } } }
func vals() -> [Int] { [V(a: 1)?.a ?? 0, V(a: -1)?.a ?? 0, V(b: 5)?.a ?? 0, V(b: -5)?.a ?? 0, P(x: 2)?.a ?? 0, P(x: 0)?.a ?? 0, P(y: 3)?.a ?? 0, P(y: -3)?.a ?? 0, N("1") == .one ? 1 : 0, N("3") == nil ? 1 : 0] }
