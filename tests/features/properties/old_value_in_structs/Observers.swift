struct Loud { var n = 1; var v: Int { get { print("get"); return n } set { print("set"); n = newValue } } }
class K { var c = 0 { didSet { print("k") } }; deinit { print("gone") } }
struct S { var a = K() { didSet { let oldValue = 1; print("own", oldValue) } }; var b = K() { didSet { print("b", oldValue.c) } }
  nonisolated(unsafe) static var s = 1 { didSet { let oldValue = "x"; print(oldValue) } } }
class G<T> { var v: T { didSet { let f = { (oldValue: Int) in oldValue }; print("g", f(2)) } }; init(_ v: T) { self.v = v } }
nonisolated(unsafe) var top = 1 { didSet { func f(oldValue: Int) -> Int { oldValue }; print("top", f(oldValue: 9)) } }
func here() { var s = S(); s.a = K(); s.b = K(); S.s += 1; let g = G("a"); g.v += "b"; print(g.v); top += 1 }
