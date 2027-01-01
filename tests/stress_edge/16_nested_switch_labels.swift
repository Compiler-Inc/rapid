func classify(_ a: Int, _ b: Int) -> Int {
    var acc = 0
    switch (a, b) {
    case (0, let y) where y > 0:
        acc += 1
        fallthrough
    case (0, _):
        acc += 10
    case (1...3, 1...5):
        switch b {
        case 1, 2:
            acc += 100
        case 3 where a == 2:
            acc += 200
        default:
            acc += 300
        }
    case let (x, y) where x == y:
        acc += x * 11
    default:
        acc -= (a + b)
    }
    return acc
}

var sum = 0
for i in -1...5 {
    for j in -1...5 {
        sum = sum &* 13 &+ classify(i, j)
    }
}
print("switch:\(sum)")

// Labeled break & continue
var trace = 0
outer: for i in 0..<6 {
    inner: for j in 0..<6 {
        if j == 1 && i == 2 { continue outer }
        if j == 3 && i == 4 { break outer }
        if j == 2 { continue inner }
        switch (i + j) % 4 {
        case 0:
            trace += i * 10 + j
        case 2:
            break inner
        default:
            trace += 1
        }
    }
}
print("label:\(trace)")
