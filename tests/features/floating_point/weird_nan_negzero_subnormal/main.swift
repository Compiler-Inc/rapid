// IEEE-754 NaN, -0.0, +0.0, Inf, subnormals, non-reassociation check
import Foundation

func hex64(_ d: Double) -> String {
    let b = d.bitPattern
    var s = String(b, radix: 16)
    while s.count < 16 { s = "0" + s }
    return s
}

let pz: Double = 0.0
let nz: Double = -0.0
let nan: Double = .nan
let inf: Double = .infinity
let ninf: Double = -.infinity
let sub: Double = Double.leastNonzeroMagnitude

print("pz=\(hex64(pz)) nz=\(hex64(nz))")
print("eq=\(pz == nz) sign=\(pz.sign == nz.sign)")
print("inv=\(hex64(1.0 / pz)) \(hex64(1.0 / nz))")
print("add=\(hex64(pz + nz)) \(hex64(nz + nz))")
print("nan=\(nan == nan) \(nan != nan) \(nan < 0) \(nan > 0) \(nan <= 0) \(nan >= 0)")
print("sub=\(sub > 0) \(sub / 2 == 0) \(hex64(sub * 2))")
print("inf=\(inf + ninf == inf) \((inf + ninf).isNaN) \(inf > 1e300)")

// Non-reassociation: (1e20 + 1.0) - 1e20 != 1e20 + (1.0 - 1e20)
@inline(never)
func nonAssoc(_ a: Double, _ b: Double) -> Double {
    (a + b) - a
}
print("nonAssoc=\(nonAssoc(1e20, 1.0)) \(nonAssoc(1e10, 1.0))")
print("minMax=\(min(nan, 3.0)) \(max(nan, 3.0)) \(min(3.0, nan)) \(max(3.0, nan))")
