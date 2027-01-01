protocol P { associatedtype A; var a: A { get } }
protocol R: P where A == Int {}
protocol S { var p: any S { get } }
class C {}
struct Own { var v: Any = 1; var o: Any? = 1; func made(_ i: Int) -> Any { i }; func made(_ s: String) -> Any { s }
    subscript(i: Int) -> Any { v }; subscript(r: Range<Int>) -> Any { v } }
struct Of<T> { var v: T; func made(_ i: Int) -> T { v }; func made(_ s: String) -> T { v } }
func g<T>(_ t: T) {}
func opt<T>(_ t: T?) {}
func meta<T>(_ t: T.Type) {}
func place<T>(_ t: inout T) {}
func many<T>(_ t: T...) {}
func lazy<T>(_ t: @autoclosure () -> T) {}
func pair<T>(_ t: T, _ u: T) -> T { t }
func gives<T>(_ t: T, _ f: () -> T) {}
func takes<T>(_ t: T, _ f: (T) -> Void) {}
func list<T, U: Sequence>(_ t: T, _ u: U) where U.Element == T {}
func back<T>(_ t: T) -> T { t }
func array<T>(_ t: T) -> [T] { [t] }
func shows<T: S>(_ t: T) {}
func object<T: AnyObject>(_ t: T) {}
func fault<T: Error>(_ t: T) {}
func inner<T: P>(_ t: T) -> T.A { t.a }
func inners<T: P>(_ t: T) -> (T, [T.A]?) { (t, [t.a]) }
func fixed<T: P>(_ t: T, _ a: T.A) -> Set<T.A> where T.A: Hashable { [a] }

func values(_ x: Any, _ e: any Error, _ s: any S, _ c: any S & C, _ o: AnyObject, _ m: any S.Type, _ k: Any?) {
    g(x)
    g((x))
    g(x as Any)
    g((x as Any))
    g(e)
    fault(e)
    shows(s)
    shows(s.p)
    object(c)
    object(o)
    meta(m)
    meta((any S).self)
    g(k)
    g(k!)
    opt(x)
    opt(k)
}
func shapes(_ x: Any, _ s: [Any]) {
    var y = x
    place(&y)
    many(x)
    lazy(x)
    _ = pair(x, x)
    gives(x) { x }
    takes(x) { _ in }
    list(x, s)
    _ = back(x)
    _ = array(x)
}
func early(_ x: [Any], _ d: [String: Any], _ i: Int, _ v: Own, _ w: Of<Any>, _ z: Any, _ k: Any?) throws {
    g(x[0])
    g(x[i])
    g(x[i + 1])
    g(x.first!)
    g(x.randomElement()!)
    g(d["a"]!)
    g(d["a", default: 1])
    g(v.v)
    g(v.o!)
    g(v.made(1))
    g(v[0])
    g(w.v)
    g(w.made(1))
    g(back(z))
    g(back(z as Any))
    g(i > 0 ? z : z)
    g(k ?? z)
    x.forEach { g($0) }
    for e in x { g(e) }
}
func members(_ p: any P, _ r: any R) {
    _ = inner(p)
    _ = inner(r)
    _ = inners(p)
    _ = inners(r)
    _ = fixed(r, 1)
}
