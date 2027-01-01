class D: G<Int> { override func g() -> String { "D.g" } }
print(here()); print(B(x: 1).n, B(a: 1).g(), G(x: "s").n, G(a: 2).g(), D(a: 4).g(), D(x: 4).n)
