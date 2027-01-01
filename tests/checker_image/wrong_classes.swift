class N {}
class M: N {}
let a = M() == N()
let b = M() != N()
struct A { var n = 1 }
let l = \A.n
let c = l != N()
let d = l == 5
