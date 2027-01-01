class C: B { override func own() -> String { "C.own" } }
let b: B = C(k: nil); let a: A = b
print(here(b)); print(b.o === b, b[nil], b.s === b, b.own(), B(k: nil).own()); print(a.o === b, a.p is V, a[b], (try? a.s) === b)
