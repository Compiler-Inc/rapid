class Cls { var n: Int = 1
  func m() { let f = { [weak self] in _ = self }; let g = { [unowned self] in _ = self }; let h = { self.n = 2 }; let i = { [unowned(unsafe) self] in _ = self }; f(); g(); h(); i() }
  class func k() -> () -> Void { { _ = Self.self } }
  func dynSelf() -> Self { keep { _ = self }; return self }
}
protocol P {}
struct Hold { var s: String }
struct NC: ~Copyable { var n: Int }
func use(_ f: () -> Void) {}
func keep(_ f: @escaping () -> Void) {}
func c1(_ a: Int, _ s: String, _ c: Cls, _ p: P) { keep { _ = (a, s, c, p) } }
func c2(_ a: Int, _ s: String, _ c: Cls, _ p: P) { use { _ = (a, s, c, p) } }
func c3() { var a = 1; var s = ""; let k = Hold(s: ""); keep { a = 2; s = "b"; _ = k }; _ = a; _ = s }
func c4() { var a = 1; var s = ""; let k = Hold(s: ""); use { a = 2; s = "b"; _ = k }; _ = a; _ = s }
func c5<T>(_ t: T, _ o: T?) { keep { _ = (t, o) }; use { _ = (t, o) } }
func c6<T>(_ t: T) { var v = t; keep { v = t }; use { v = t } }
func c7(_ f: @escaping (Int) -> Int, _ g: (Int) -> Int) { keep { _ = f(1) }; use { _ = g(1) } }
func c8(_ x: inout Int, _ y: inout String) { use { x = 1; y = "" } }
func c9() { func l1() {}; func l2(_ x: Int) -> String { "" }; let s = ""; func l3() { _ = s }; var n = 0; func l4() { n += 1 }; l1(); _ = l2(1); l3(); l4() }
func c10(_ a: Int) { keep { [a] in _ = a }; keep { [b = a + 1, c = "x"] in _ = (b, c) } }
func c11(_ c: Cls?) { keep { [weak c] in _ = c }; keep { [weak d = c] in _ = d } }
func c12<T: P>(_ t: T) -> () -> any P { { t } }
func c13() { let a: (Int, String) = (1, ""); let m: Any.Type = Int.self; let i: Int.Type = Int.self; keep { _ = (a, m, i) } }
func c14(_ v: Int...) { keep { _ = v } }
func c15() { let f: (Int, Int) -> Int = { $0 + $1 }; let g: (String) throws -> Void = { _ in }; let h: () async -> Int = { 1 }; _ = (f, g, h) }
func c16<T>(_ t: T) { func loc<U>(_ u: U) -> (T, U) { (t, u) }; _ = loc(1) }
func c17() { let x = Cls(); use { [unowned x] in _ = x }; use { [weak x] in _ = x } }
func c18() { let g: @MainActor () -> Void = {}; let h: @Sendable () -> Void = {}; _ = (g, h) }
func c19(_ a: consuming NC) { use { _ = a.n } }
func c20() { let z: Int; z = 1; keep { _ = z }; var w: String; w = ""; w += "a"; keep { _ = w } }
actor Act { var n: Int = 0; func m() { use { self.n = 1 }; Task { self.n = 2 } } }
func c21(_ x: @autoclosure () -> Int) {}
func c22(_ a: Int, _ c: Cls) { c21(a + c.n) }
struct SS { var a: String; func m() { keep { _ = self }; use { _ = self } }; mutating func mm() { use { self.a = "" } } }
func c23() { let e: () = (); var ev: () = (); keep { _ = e; ev = () } }
func c24() { lazy var q = 5; use { _ = q }; let (a, b) = (1, "s"); keep { _ = (a, b) } }
