use(Derived()); use(Base<Int>())
let d = Derived(); print(d.f(nil), d.g(nil, nil))
let b: Base<Int> = d
print(b.f(1), b.g(2, 3))
