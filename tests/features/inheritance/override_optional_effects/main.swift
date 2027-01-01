await use(A()); await use(B()); let a: A = B(); print((try? a.t(1)) as Any, await a.s(2, "two"), (try? await a.st(5)) as Any)
