class C: B<O> { override func own() -> String { "C.own" } }
class E: D { override func own() -> String { "E.own" } }
let b: B<O> = C(O()); let a: A<O> = b; let d: D = E(); let a2: A<O> = d
print(here(b, d)); print(b.a(nil), b.b().n, b.own(), d.a(nil), d.b().n, d.own()); print(a.a(O()), a.b()!.n, a2.a(O()), a2.b()!.n)
