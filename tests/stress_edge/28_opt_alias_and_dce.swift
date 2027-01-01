struct Pair { var a: Int; var b: Int }

@inline(never)
func mutatePair(_ p: inout Pair, _ k: Int) -> Int {
    let old = p.a
    p.a = p.b &+ k
    p.b = old ^ k
    return p.a
}

@inline(never)
func earlyBreak(_ xs: [Int]) -> Int {
    var acc = 7
    for i in 0..<xs.count {
        acc = acc &* 31 &+ xs[i]
        if xs[i] == -1 {
            acc = acc ^ 0xFF
            break
        }
        acc &+= 1
    }
    return acc
}

@inline(never)
func flipSign(_ x: Int) -> Int {
    return -x
}

var p = Pair(a: 3, b: 9)
let r1 = mutatePair(&p, 4)
let r2 = mutatePair(&p, -2)
let eb1 = earlyBreak([1, 2, 3, -1, 99, 100])
let eb2 = earlyBreak([4, 5, 6])
print("opt:\(r1),\(r2),\(p.a),\(p.b)|\(eb1),\(eb2)|\(flipSign(0)),\(flipSign(-1)),\(flipSign(42))")
