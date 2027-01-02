// Optimizer soundness torture: aliasing inout arrays, LICM div/overflow, FP rounding
@inline(never)
func mutateAliased(_ a: inout [Int], _ b: inout [Int]) {
    for i in 0..<a.count {
        a[i] += b[i]
        b[i] = a[i] * 2
    }
}

@inline(never)
func guardedDiv(_ xs: [Int], d: Int) -> Int {
    var acc = 0
    for i in 0..<xs.count {
        if d != 0 && xs[i] > 0 {
            acc += xs[i] / d
        } else {
            acc -= 1
        }
    }
    return acc
}

@inline(never)
func deadLoopWithCheck(_ n: Int) -> Int {
    var acc = 0
    for i in 0..<n {
        acc &+= (i &* 3) ^ (i &>> 1)
    }
    return acc
}

@inline(never)
func fpCancel(_ xs: [Double]) -> Double {
    var s = 0.0
    for x in xs {
        s = (s + x) - s
    }
    return s
}

@inline(never)
func sliceMutate() -> [Int] {
    var arr = [10, 20, 30, 40, 50]
    let copy = arr
    arr[2] = 999
    var slice = arr[1...3]
    slice[2] = 777
    return copy + arr + Array(slice)
}

var x = [1, 2, 3, 4]
var y = [10, 20, 30, 40]
mutateAliased(&x, &y)
print("xy=\(x) \(y)")
print("gdiv=\(guardedDiv([10, -2, 20, 0, 30], d: 5)) \(guardedDiv([1, 2], d: 0))")
print("dead=\(deadLoopWithCheck(100))")
print("fp=\(fpCancel([1e16, 1.0, 1e16, 2.0]))")
print("slice=\(sliceMutate())")
