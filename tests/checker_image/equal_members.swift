protocol Extra { func extra() -> Int }
protocol Outer { associatedtype A; var a: A { get } }
protocol Sub: Outer where A: Extra {}
protocol Deep { associatedtype O: Outer; var o: O { get } }
struct One: Extra { func extra() -> Int { 1 } }
struct Out: Sub { var a = One() }
struct In: Deep { var o = Out() }

func show<T: Extra>(_ t: T) -> T { t }
func left<T: Outer, U: Sub>(_ t: T, _ u: U) -> T.A where T.A == U.A { _ = show(u.a); return show(t.a) }
func right<T: Outer, U: Sub>(_ t: T, _ u: U) -> U.A where U.A == T.A { _ = show(u.a); return show(t.a) }
func far<T: Deep, U: Sub>(_ t: T, _ u: U) -> Int where T.O.A == U.A { show(t.o.a).extra() + t.o.a.extra() }
func three<T: Outer, U: Sub, V: Outer>(_ t: T, _ u: U, _ v: V) -> Int where T.A == V.A, V.A == U.A { show(t.a).extra() + v.a.extra() }
func whole<T: Deep, U: Sub>(_ t: T, _ u: U) -> Int where T.O == U { show(t.o.a).extra() }
struct Both<T: Outer, U: Sub> where T.A == U.A { var t: T; var u: U; func both() -> U.A { show(t.a) } }
extension Outer { func with<U: Sub>(_ u: U) -> A where U.A == A { show(a) } }

let l = left(Out(), Out())
let r = right(Out(), Out())
let f = far(In(), Out())
let t = three(Out(), Out(), Out())
let w = whole(In(), Out())
let b = Both(t: Out(), u: Out()).both()
let e = Out().with(Out())
