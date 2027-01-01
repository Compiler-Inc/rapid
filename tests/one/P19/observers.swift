// The source of observers.tt: observed properties, places within places, addressors, generic storage.
func n() -> Int { return n() }
func st() -> String { return st() }
func take(_ s: inout String) {}
func two(_ a: inout Int, _ b: inout Int) {}
func see(_ s: String) {}
struct S { var a: Int; var b: String; var t: (Int, String) }

struct O {
    var simple: String { didSet { see(simple) } }
    var old: String { didSet { see(oldValue) } }
    var will: String { willSet { see(newValue) } }
    var both: String { willSet { see(newValue) } didSet { see(oldValue) } }
    var part: S { didSet { } }
}
func obs01(_ o: inout O) { o.simple = st() }
func obs02(_ o: inout O) { take(&o.simple) }
func obs03(_ o: inout O) { take(&o.old) }
func obs04(_ o: inout O) { take(&o.will) }
func obs05(_ o: inout O) { o.part.a = n() }
func obs06(_ o: O) -> String { return o.old }

class P1 {
    var simple: String { didSet { see(simple) } }
    var old: String { didSet { see(oldValue) } }
    final var fin: String { willSet { see(newValue) } didSet { } }
    var plain: Int
    init(_ s: String) { simple = s; old = s; fin = s; plain = n() }
}
class P2: P1 {
    override var plain: Int { didSet { } }
    override var simple: String { willSet { see(newValue) } didSet { see(oldValue) } }
}
func obs07(_ p: P2) { p.plain = n() }
func obs08(_ p: P2, _ q: P2) { two(&p.plain, &q.plain) }

struct W {
    var tup: (Int, String) { get { return (n(), st()) } set { } }
    var s: S { get { return s } set { } }
    subscript(_ i: Int) -> S { get { return s } set { } }
    static var kind: Int { get { return n() } set { } }
    static subscript(_ i: Int) -> Int { get { return i } set { } }
    var ptr: UnsafeMutablePointer<S>
    var adr: S { unsafeAddress { return UnsafePointer(ptr) } nonmutating unsafeMutableAddress { return ptr } }
}
func within01(_ w: inout W) { w.tup.0 = n() }
func within02(_ w: inout W) { w.s.b = st() }
func within03(_ w: inout W) -> String { return w.s.b }
func within04(_ w: inout W) { take(&w[n()].b) }
func within05(_ w: inout W) { w[n()].t.1 = st() }
func within06() { W.kind = n() }
func within07() { two(&W.kind, &W[n()]) }
func within08(_ w: W) -> Int { return w.adr.a }
func within09(_ w: W) { w.adr.a = n() }
func within10(_ w: W) { take(&w.adr.b) }
func within11(_ w: W) -> S { return w.ptr.pointee }
func within12(_ w: W) { w.ptr.pointee.a = n() }
func within13(_ w: W) { w.ptr[n()].b = st() }
func within14(_ a: inout [S]) { a[n()].a = n() }
func within15(_ a: inout [S]) -> Int { return a[n()].a }
func within16(_ d: inout [String: Int], _ k: String) { d[k] = n() }

class CC {
    var s: S
    var next: CC?
    var comp: S { get { return s } set { s = newValue } }
    init(_ x: S) { s = x; next = self }
}
func link01(_ c: CC) { c.s.a = n() }
func link02(_ c: CC) { c.comp.b = st() }
func link03(_ c: CC) { c.next?.s.b = st() }
func link04(_ c: CC) { c.next!.next?.comp.a = n() }
func link05(_ c: CC) -> Int { return c.next!.s.a }
func link06(_ c: CC) { take(&c.next!.s.b) }
func link07(_ x: inout Int!) { x = n() }
func link08(_ x: inout S!) -> Int { return x.a }

struct Gen<T, U> {
    var t: T
    var u: U { didSet { } }
    var both: (T, U)
    subscript<V>(_ v: V) -> T { get { return t } set { t = newValue } }
}
func gen01<T>(_ g: inout Gen<T, Int>, _ v: T) { g.t = v; g.u = n(); g.both.0 = v; g.both.1 = n() }
func gen02<T>(_ g: inout Gen<T, Int>, _ v: T) { g[n()] = v }
func gen03<T>(_ g: inout Gen<T, T>) -> T { return g[st()] }
func gen04(_ g: inout Gen<Int, String>) { take(&g.u); two(&g.t, &g.both.0) }
class Node<T> {
    var v: T
    var o: T { didSet { } }
    final var f: T
    init(_ x: T) { v = x; o = x; f = x }
}
func gen05<T>(_ c: Node<T>, _ v: T) -> T { c.v = v; c.o = c.v; c.f = c.o; return c.f }
func gen06(_ c: Node<Int>) { two(&c.v, &c.f) }
