@inline(never) func id<T>(_ x: T) -> T { x }

let big = id(1.0e16)
let one = id(1.0)
let r1 = (big + one) - big
let r2 = (big - big) + one
print("assoc:\(r1),\(r2)")

let nz = id(-0.0)
let pz = id(0.0)
let nan = id(Double(-1.0)).squareRoot()
let inf = id(Double.infinity)
print("mul0:\((nz * 2.0).bitPattern),\((pz * -1.0).bitPattern),\((nan * 0.0).isNaN),\((inf * 0.0).isNaN)")
print("add0:\((nz + nz).bitPattern),\((nz + pz).bitPattern),\((pz + nz).bitPattern)")
