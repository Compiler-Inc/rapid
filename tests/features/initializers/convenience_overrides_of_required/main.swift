class D: B { override func g() -> String { "D.g" } }
print(make(A.self), make(B.self), make(C.self), B(a: 1).g(), C(x: 5).g(), D(a: 1).g(), D(x: 4).n)
