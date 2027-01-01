struct B { var n = 1 }
struct A { var b = B() }
let l = \A.b.n
let k: KeyPath<A, Int> = \A.b.n
let w: WritableKeyPath<A, Int> = \A.b.n
let a = l == k
let b = l == w
let c = k == w
let d = k == l
let e = l != k
let f = (l as AnyKeyPath) == k
let g = (\A.b).appending(path: \.n)
let h = l == g
let i = \A.b.n == k
