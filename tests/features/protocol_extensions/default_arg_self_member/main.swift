let a: Double = 1.0
let b: Double = 1.0 + 1e-10
let c: Float = 1.0
let d: Float = 1.0 + 1e-5
print(a.closeTo(b), a.closeTo(1.1), a.nearZero(), (1e-12 as Double).nearZero())
print(c.closeTo(d), c.closeTo(1.1), (1e-5 as Float).nearZero())
print(Meter(raw: 1).scaled().raw, Meter(raw: 1).scaled(by: Meter(raw: 9)).raw)
