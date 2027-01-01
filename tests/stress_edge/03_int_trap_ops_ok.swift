@inline(never) func id<T>(_ x: T) -> T { x }

let a = (id(Int.max) - id(1)) + id(1)
let b = (id(Int.min) + id(1)) - id(1)
let c = -(id(Int.min) + id(1))
let d = id(Int.min) / id(2)
let e = id(Int.min) % id(2)
let f = id(UInt(1)) - id(1)
let g = id(Int8(126)) + id(1)
let h = id(Int8(-127)) - id(1)
let i = id(UInt8(255)) * id(1)
let j = id(Int32(46340)) * id(Int32(46340))
print("ok:\(a),\(b),\(c),\(d),\(e),\(f),\(g),\(h),\(i),\(j)")
