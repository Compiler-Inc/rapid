struct Int { var v: Double }
func + (a: Int, b: Int) -> Int { return Int(v: a.v + b.v) }
let k = Int(v: 1)
let t01 = k + k
let t02 = 1 + 2
let t03: Int = k
let t04 = k.v * 2
let t05: Swift.Int = 3
let t06 = t05 + 1
