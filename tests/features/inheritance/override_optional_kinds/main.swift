use(A()); use(B())
let a: A = B()
print(a.s("another string that is on the heap for sure"), a.o(Obj(1)), a.p(Obj(2)), a.e(.a), a.e(.b(3)), a.b(true, 5), a.big(Big()), a.arr([1, 2]), a.any(4), a.any("x"), a.fl(1, 2))
