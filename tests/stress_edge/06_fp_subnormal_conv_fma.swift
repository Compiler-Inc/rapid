@inline(never) func id<T>(_ x: T) -> T { x }

let subD = id(Double.leastNonzeroMagnitude)
let subF = id(Float.leastNonzeroMagnitude)
print("subD:\(subD.bitPattern) half:\((subD * 0.5).bitPattern) dbl:\((subD * 2.0).bitPattern) isSub:\(subD.isSubnormal)")
print("subF:\(subF.bitPattern) half:\((subF * 0.5).bitPattern) dbl:\((subF * 2.0).bitPattern) isSub:\(subF.isSubnormal)")

// Double <-> Float conversions
let d1: Double = id(1.0 + 1.0e-7)
let f1 = Float(d1)
let d2 = Double(f1)
print("df:\(f1.bitPattern),\(d2.bitPattern)")

let dBig: Double = id(1.0e300)
let fBig = Float(dBig)
print("dBig_inf:\(fBig.isInfinite)")

let dSmall: Double = id(1.0e-40)
let fSmall = Float(dSmall)
print("dSmall_sub:\(fSmall.isSubnormal),\(fSmall.bitPattern)")

// Rounding modes
let vals: [Double] = [-3.5, -2.5, -1.5, -0.5, -0.0, 0.0, 0.5, 1.5, 2.5, 3.5]
for x in vals {
    print("r:\(x.rounded(.toNearestOrEven)),\(x.rounded(.toNearestOrAwayFromZero)),\(x.rounded(.down)),\(x.rounded(.up)),\(x.rounded(.towardZero))")
}

// FMA vs separate mul+add sensitivity
let a: Double = id(1.0000000000000002)
let b: Double = id(1.0000000000000002)
let c: Double = id(-1.0000000000000004)
let sep = a * b + c
let fma = c.addingProduct(a, b)
print("fma:\(sep.bitPattern),\(fma.bitPattern)")
