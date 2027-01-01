class C { var n = 0; func m(_ x: Int) -> Int { x }
  func sf() -> () -> Int { { self.n } }
  func wk() -> () -> Int { { [weak self] in self?.n ?? 0 } }
  func un() -> () -> Int { { [unowned self] in self.n } }
  func uu() -> () -> Int { { [unowned(unsafe) self] in self.n } }
  static func st() -> () -> C.Type { { self } }
}
struct S { var a: Int; var s: String }
func take(_ f: () -> Int) -> Int { f() }
func takeg<T>(_ f: (T) -> T, _ x: T) -> T { f(x) }
func val(_ a: Int, _ s: String) -> () -> String { { _ = a; return s } }
func box() -> () -> Int { var i = 0; return { i += 1; return i } }
func ne(_ s: String) -> Int { var i = 0; let r = take { i += 1; return i + s.count }; return r + i }
func gen<T>(_ x: T) -> () -> T { { x } }
func lst(_ k: Int) -> Int { var t = 0
  func add(_ x: Int) -> Int { t += x; return x == 0 ? k : add(x - 1) }
  return add(3) + take { add(1) } }
func lval(_ k: Int) -> (Int) -> Int { func g(_ x: Int) -> Int { x + k }; return g }
func pg() -> Int { takeg({ $0 + 1 }, 4) }
func pv(_ f: (Int) -> Int) -> Int { takeg(f, 4) }
func lst2(_ e: [Int]) -> [Int] { e.map { $0 + 1 } }
func cl(_ s: String, _ i: Int) -> () -> Int { { [x = s, i] in x.count + i } }
