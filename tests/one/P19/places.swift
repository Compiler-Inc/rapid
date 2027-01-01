// The source of places.tt. No literals: they belong to another package.
func id(_ i: Int) -> Int { return i }
func n() -> Int { return n() }
func st() -> String { return st() }
func take(_ s: inout String) {}
func two(_ a: inout Int, _ b: inout Int) {}
func thr(_ s: inout String) throws {}

struct P { var x: Int; var s: String; var c: C; var t: (Int, String) }
class C {
    var x: Int
    var s: String
    final var fs: String
    final let l: String
    final var p: P
    weak var w: C?
    unowned var u: C
    unowned(unsafe) var uu: C
    var z: Int { get { return n() } set { } }
    init(_ o: C) { x = n(); s = st(); fs = st(); l = st(); p = o.p; u = o; uu = o }
}
struct G {
    var n1: Int { get { return n() } set { } }
    var n2: Int { get { return n() } set { } }
    var gm: Int { mutating get { return n() } }
    var ns: Int { get { return n() } nonmutating set { } }
    subscript(i: Int, s: String) -> String { get { return s } set { } }
    var kept: String
    var cr: String { _read { yield kept } _modify { yield &kept } }
}
struct H { var g: G; var a: P }

func stored01(_ p: P) -> String { return p.s }
func stored02(_ p: inout P) -> String { return p.s }
func stored03(_ p: inout P, _ s: String) { p.s = s }
func stored04(_ p: inout P) { take(&p.s) }
func stored05(_ p: inout P) { p.t.1 = st() }
func stored06(_ a: inout Int, _ b: inout Int) { a = b }
func stored07(_ a: inout Int, _ b: inout Int) { (a, b) = (b, a) }
func final01(_ c: C) -> String { return c.fs }
func final02(_ c: C) { c.fs = st() }
func final03(_ c: C) { take(&c.fs) }
func final04(_ c: C) { c.p.s = st() }
func final05(_ c: C) -> String { return c.p.s }
func final06(_ c: C) -> String { return c.l }
func class01(_ c: C) -> String { return c.s }
func class02(_ c: C) { c.s = st() }
func class03(_ c: C) { take(&c.s) }
func class04(_ c: C) -> Int { return c.z }
func class05(_ c: C) { c.z = n() }
func class06(_ c: C) { two(&c.x, &c.z) }
func weak01(_ c: C) -> C? { return c.w }
func weak02(_ c: C, _ d: C) { c.w = d }
func weak03(_ c: C) -> C { return c.u }
func weak04(_ c: C, _ d: C) { c.u = d }
func weak05(_ c: C, _ d: C) { c.uu = d }
func weak06(_ c: C) -> C { return c.uu }
func prop01(_ g: inout G) { g.n1 = id(n()) }
func prop02(_ g: inout G) { two(&g.n1, &g.n2) }
func prop03(_ g: inout G) -> Int { return g.gm }
func prop04(_ g: G) { g.ns = n() }
func prop05(_ g: inout G) { g[id(n()), st()] = st() }
func prop06(_ g: inout G) { take(&g[id(n()), st()]) }
func prop07(_ g: inout G) -> String { return g[id(n()), st()] }
func prop08(_ g: inout G) { take(&g.cr) }
func prop09(_ g: G) -> String { return g.cr }
func prop10(_ g: inout G) { g.cr = st() }
func prop11(_ h: inout H) { two(&h.g.n1, &h.a.x) }
func prop12(_ g: inout G) throws { try thr(&g[n(), st()]) }
func prop13(_ c: C) throws { try thr(&c.s) }
func prop14(_ h: inout H) -> Int { return h.g.n1 }

protocol Q { var v: String { get set }; static var sv: Int { get set } }
func gen01<T: Q>(_ t: T) -> String { return t.v }
func gen02<T: Q>(_ t: inout T) -> String { return t.v }
func gen03<T: Q>(_ t: inout T) { t.v = st() }
func gen04<T: Q>(_ t: inout T) { take(&t.v) }
func gen05<T: Q>(_ t: T.Type) { t.sv = n() }
func gen06<T>(_ x: inout T, _ y: T) { x = y }
struct Box<T> { var v: T; var w: T { get { return v } set { v = newValue } } }
func gen07<T>(_ b: inout Box<T>, _ t: T) -> T { b.w = t; return b.w }
func gen08<T>(_ b: Box<T>) -> T { return b.v }
func gen09(_ b: inout Box<Int>) -> Int { b.w = n(); return b.w }

func chain01(_ x: inout Int?) { x? = n() }
func chain02(_ c: C?) { c?.x = n() }
func chain03(_ p: inout P?) { p?.s = st() }
func force01(_ x: inout Int?) { x! = n() }
func force02(_ x: inout String?) { take(&x!) }

struct I {
    var a: Int
    var b: Int { @storageRestrictions(initializes: a) init { a = newValue } get { return a } set { a = newValue } }
    init() { b = n(); self.b = id(n()) }
}
struct E {
    var t: Int { get throws { return n() } }
    var u: Int { get async { return n() } }
}
func eff01(_ e: E) throws -> Int { return try e.t }
func eff02(_ e: E) async -> Int { return await e.u }
@MainActor class M1 { var z: String; init() { z = st() } }
func hop01(_ m: M1) async -> String { return await m.z }
actor AC { var q: Int; init() { q = n() } }
func hop02(_ a: AC) async -> Int { return await a.q }

var g0: Int = n()
func glob01() -> Int { return g0 }
func glob02() { g0 = n() }
func glob03() { two(&g0, &GS.s) }
struct GS { static var s: Int = n(); static let l: String = st() }
func glob04() -> String { return GS.l }
