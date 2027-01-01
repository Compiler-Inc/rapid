func run() { var o = Outer(); o.inner.n = 9; print(o.inner.n, Outer.Inner().n) }
