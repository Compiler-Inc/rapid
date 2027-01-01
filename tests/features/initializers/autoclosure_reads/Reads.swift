@inline(never) func text(_ s: String?) -> String? { s }
func own(_ a: Bool, _ b: @autoclosure () -> Bool) -> Bool { a && b() }
struct S {
    let a: String, b: String?, c: String, d: Bool, e: Bool, f: Int, g: String
    init(_ s: String?, _ n: Int) {
        a = s ?? "none"
        b = text(s)
        c = b ?? a
        d = n > 1 && b.flatMap { $0.count > 2 ? $0 : nil } == nil
        e = n > 0 || a.count == n || c == "x"
        f = n > 2 ? (n > 3 && d ? 1 : 2) : a.count
        g = b ?? text(a) ?? c
    }
}
struct M { var x: Int; var y: Int?; var z: Int
    init(_ n: Int) { x = n; x += 1; y = n > 1 ? n : nil; z = y ?? x; z += 1; y = nil } }
class Base { let n: Int; init(_ n: Int) { self.n = n } }
final class C: Base { let a: Int?; let b: Int; var c: Bool
    override init(_ n: Int) { a = n > 1 ? n : nil; b = a ?? n * 2; c = n > 0 && b > 2; super.init(b) }
    convenience init?(_ s: String?) { guard let s, s.count > 0 && s != "q" else { return nil }; self.init(s.count) } }
enum Err: Error { case bad }
struct T { let a: Int; let b: [Int]; let c: Int
    init(_ s: [Int]?) throws { let r = s ?? []; b = r.filter { $0 > 0 }; a = b.count == r.count && b.count > 0 ? b.count : 0; guard a > 0 || b.isEmpty else { throw Err.bad }; c = b.first ?? a } }
struct G<V> { let v: V?; let w: V; init(_ v: V?, _ d: V) { self.v = v; w = self.v ?? d } }
struct Pair { let a: Bool; var b: (Int, String); init(_ n: Int) { b.0 = n; a = own(true, own(true, b.0 > 1)); b.1 = "\(a)" } }
enum Side { case x(Bool); init(_ n: Int) { let k: Int; k = n; self = .x(own(true, k > 1)) } }
func later(_ a: Bool, _ b: @autoclosure @escaping () -> Bool) -> Bool { let f = b; return a && f() }
class Held { let a: Bool; var b: Int; init(_ n: Int) { b = n; a = later(true, self.b > 1) } }
class Watched { var seen = ""; var n: Int { didSet { if own(true, n > 7) { seen += "\(oldValue)" } } }; init(_ n: Int) { self.n = n } }
final class Loud: Watched { override var n: Int { get { seen += "g"; return super.n } set { super.n = newValue } } }
