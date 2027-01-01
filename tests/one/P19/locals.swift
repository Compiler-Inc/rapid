// The source of locals.tt: local variables, boxes, weak variables, reads through chains, existentials, noncopyable values.
func n() -> Int { return n() }
func st() -> String { return st() }
func b() -> Bool { return b() }
func take(_ s: inout String) {}
func add(_ a: inout Int, _ i: Int) {}
func run(_ f: () -> Void) {}
func keep(_ f: @escaping () -> Void) {}
struct S { var a: Int; var b: String }
class C { var s: S; var next: C?; weak var w: C?; init(_ x: S) { s = x } }

func local01() -> Int { var x = n(); x = n(); add(&x, n()); return x }
func local02() -> Int { let x: Int; if b() { x = n() } else { x = n() }; return x }
func local03() -> Int { var x = n(); run { x = n() }; return x }
func local04() -> Int { var x = n(); keep { x = n() }; x = n(); return x }
func local05() -> String { var s = S(a: n(), b: st()); s.b = st(); take(&s.b); return s.b }
func local06(_ c: C) -> C? { weak var w = c; w = c; return w }
func local07(_ c: C) -> C { unowned var u = c; u = c; return u }
func local08() -> Int { var t = (n(), st()); t.0 = n(); take(&t.1); return t.0 }
func local09() { var x: Int; x = n(); add(&x, x) }

func chain01(_ c: C?) -> Int? { return c?.s.a }
func chain02(_ c: C) -> String? { return c.next?.next?.s.b }
func chain03(_ c: C) -> Int? { return c.w?.s.a }
func chain04(_ s: S?) -> String? { return s?.b }
func chain05(_ s: inout S?) -> Int? { return s?.a }
func chain06(_ c: C) { c.w?.s.a = n() }
func chain07(_ c: C) { add(&c.next!.s.a, c.s.a) }

protocol Q { var v: String { get set }; var g: Int { get } }
protocol R: AnyObject { var v: String { get set } }
func exist01(_ q: any Q) -> String { return q.v }
func exist02(_ q: inout any Q) { q.v = st() }
func exist03(_ q: inout any Q) { take(&q.v) }
func exist04(_ r: any R) { r.v = st() }
func exist05(_ r: any R) -> String { return r.v }
extension Q { var e: Int { get { return g } nonmutating set { } } }
func exist06(_ q: any Q) -> Int { q.e = n(); return q.e }

struct NC: ~Copyable { var s: String; var i: Int { get { return n() } set { } } }
func owned01(_ x: borrowing NC) -> String { return x.s }
func owned02(_ x: inout NC) { x.s = st(); x.i = n(); take(&x.s) }
func owned03(_ x: inout NC, _ y: consuming NC) { x = y }

func boxed01(_ s: inout S) { run { s.a = n() } }
func boxed02(_ x: Int) -> () -> Int { var x = x; return { add(&x, n()); return x } }
struct Conf { var a: String; var fin: String { didSet { fin = a } }; init() { a = st(); fin = a; take(&fin) } }
struct Sw { var a: S; mutating func f() { let t = a; self.a = t; self = Sw(a: a); a.a = n() } }
