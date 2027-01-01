class C: B { override func own2() -> String { "C.own2" } }
let b: B = C(); let a: A = b; let v = V()
print(here(b)); print(base(b))
print(b.a(nil), b.a(v), b.b() is V, b.d((nil, 3)), b.f(nil), b.g(nil), b.h(nil), b.i().w(), b.k().v(), b.l(nil), b.m(nil), b.n(nil), b.own(), b.own2(), b.z())
print(a.a(v), a.b() is V, a.d((v, 4)), a.f(v), a.g(v), a.h(v), a.i()!.w(), a.k()!.v(), a.m(v), a.n((v, 5)))
