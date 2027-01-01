class D: B { override func g() -> String { "D.g" } }
print(here()); print(B(x: 1).n, B(a: 1).g(), D(a: 4).g())
