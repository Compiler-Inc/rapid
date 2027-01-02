@inline(never) func id<T>(_ x: T) -> T { x }

let inf = id(Double.infinity)
let ninf = id(-Double.infinity)
print(ninf < inf, inf == inf, ninf == -inf, ninf.bitPattern == 0xfff0000000000000)

@inline(never) func passFloat(_ x: Float) -> Float { x }
let f = passFloat(Float.infinity)
let nf = passFloat(-Float.infinity)
print(nf < f, nf.bitPattern == 0xff800000)
