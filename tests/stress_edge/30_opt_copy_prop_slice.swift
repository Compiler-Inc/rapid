@inline(never)
func touchSlice(_ s: ArraySlice<Int>, _ mod: Bool) -> Int {
    var local = s
    if mod {
        local[local.startIndex] &+= 50
    }
    var sum = 0
    for v in local { sum &+= v }
    return sum
}

@inline(never)
func genericFirst<T>(_ s: ArraySlice<T>) -> T {
    return s[s.startIndex]
}

let base = [10, 20, 30, 40, 50, 60]
let sl = base[2..<5]
let a = touchSlice(sl, false)
let b = touchSlice(sl, true)
let c = genericFirst(sl)
print("slice:\(a),\(b),\(c),\(Array(sl)),\(base)")
