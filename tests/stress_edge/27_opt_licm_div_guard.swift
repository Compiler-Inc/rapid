@inline(never)
func guardedLoop(_ n: Int, _ denom: Int, _ enable: Bool, _ arr: [Int]) -> Int {
    var acc = 0
    for i in 0..<n {
        if enable {
            acc &+= 1000 / denom
        }
        if i < arr.count {
            acc &+= arr[i]
        }
    }
    return acc
}

let a = guardedLoop(10, 0, false, [1, 2, 3])
let b = guardedLoop(10, 5, true, [1, 2, 3])
let c = guardedLoop(5, 0, false, [])
print("licm:\(a),\(b),\(c)")
