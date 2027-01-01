class Base {}
final class Derived: Base {}
struct Pair<T> {
    var t: T, o: T?, a: [T], d: [String: T], p: (T, Int), oo: T??
    init(_ t: T) { self.t = t; o = t; a = [t]; d = ["a": t]; p = (t, 1); oo = t; print("Pair", T.self) }
    var fn: () -> T { { print("fn", T.self); return t } }
    func mt() -> T { print("mt", T.self); return t }
    func ma() -> [T] { print("ma", T.self); return a }
    func mo() -> T? { print("mo", T.self); return o }
    func th() throws -> T? { print("th", T.self); return o }
    subscript(_ i: Int) -> T { print("sub", T.self); return t }
    subscript(o i: Int) -> T? { print("sub?", T.self); return o }
    func other<U>(_ u: U) -> U? { print("other", T.self, U.self); return u }
}
struct Holder { var h: Double = 2.5; var b: Int8 = 3; var c: Character = "c"; var no: Int8? = nil
    func gen<T>(_ t: T) -> T? { print("gen", T.self); return t } }
func pair<T>(_ t: T) -> Pair<T> { print("pair", T.self); return Pair(t) }
func opt<T>(_ t: T) -> T? { print("opt", T.self); return t }
func arr<T>(_ t: T) -> [T] { print("arr", T.self); return [t] }
func dict<T>(_ t: T) -> [String: T] { print("dict", T.self); return ["a": t] }
func same<T>(_ t: T) -> T { print("same", T.self); return t }
func fun<T>(_ t: T) -> () -> T { print("fun", T.self); return { t } }
func strip<T>(_ t: T?) -> T { print("strip", T.self); return t! }
func list<T>(_ t: [T]) -> [T] { print("list", T.self); return t }
func holder(_ there: Bool) -> Holder? { there ? Holder() : nil }
func show(_ v: Any) { print("=", type(of: v), v is Base ? "object" : v) }
func takeOpt(_ x: Any?) { print("takeOpt", x == nil); show(x as Any) }
func takeBase(_ x: Base?) { print("takeBase", x == nil) }
func takeAll(_ x: [Any]) { print("takeAll", x.count); show(x[0]) }
func takeBases(_ x: [Base]) { print("takeBases", x.count) }
func takeDict(_ x: [String: Any]) { print("takeDict", x.count) }
func takeText(_ x: (any CustomStringConvertible)?) { print("takeText", x == nil) }
