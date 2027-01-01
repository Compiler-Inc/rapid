@inline(never)
func runMiniBuf(_ n: Int) -> Int64 {
    var b = MiniBuf<Int>()
    for i in 0..<n {
        b.push(i)
    }
    var sum: Int64 = 0
    for _ in 0..<(n / 2) {
        sum &+= Int64(b.popLastValue())
    }
    return sum &+ Int64(b.count)
}

print(runMiniBuf(20))
