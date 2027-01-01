protocol P {}
protocol Q { associatedtype A; var a: A { get } }
func gp<T: P>(_ t: T) {}
func gm<T: P>(_ t: T.Type) {}
func number<T: Q>(_ t: T) where T.A == Int {}
func set<T: Q>(_ t: T) -> Set<T.A> where T.A: Hashable { [t.a] }
func two<T: P>(_ t: T, _ u: T) {}
func use(_ x: any P, _ s: [any P], _ q: any Q, _ c: Bool) {
    gp(x)
    gp(s[0])
    gp(s.first!)
    gp(x as any P)
    gp((x as any P))
    gp(c ? x : x)
    gm(type(of: x))
    two(x, x)
    number(q)
    _ = set(q)
}
