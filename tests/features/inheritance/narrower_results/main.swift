class C: B { override func own() -> String { "C.own" }; override func d() -> P { super.d() } }
let b: B = C(); let a: A = b
print(await here(b)); let g = await b.g().m, h = await a.g()!.m; print(b.c(nil), b.d().m, b.e().m, b.f().m, g, b.h.m, b.own())
print(a.c(P.self), a.d().m, a.e()!.m, try a.f()!.m, h, a.h!.m)
