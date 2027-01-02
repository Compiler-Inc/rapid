@inline(never)
func checksum(_ rounds: Int) -> UInt64 {
    let text = "Aé\0Z"
    var sum: UInt64 = 0
    for _ in 0..<rounds {
        sum = sum &+ text.utf8.map { UInt64($0) &* 3 }.reduce(9, &+)
    }
    return sum
}

@inline(never)
func total(_ values: [Int], _ rounds: Int) -> Int64 {
    var sum: Int64 = 0
    for _ in 0..<rounds {
        sum = sum &+ values.map { Int64($0) &- 2 }.reduce(-5, &+)
    }
    return sum
}

nonisolated(unsafe) var seen: UInt64 = 0
@inline(never)
func effects(_ rounds: Int) -> UInt64 {
    let text = "B"
    var sum: UInt64 = 0
    for _ in 0..<rounds {
        sum = sum &+ text.utf8.map { byte in
            seen &+= 1
            return UInt64(byte) &+ seen
        }.reduce(0, &+)
    }
    return sum
}

@inline(never)
func changing(_ rounds: Int) -> UInt64 {
    var text = ""
    var sum: UInt64 = 0
    for _ in 0..<rounds {
        sum = sum &+ text.utf8.map { UInt64($0) }.reduce(0, &+)
        text += "a"
    }
    return sum
}

for n in [0, 1, 5, 127] {
    precondition(checksum(n) == UInt64(n) * 1566)
    precondition(total([2, -9, 6], n) == Int64(n) * -12)
    precondition(total([], n) == Int64(n) * -5)
}
precondition(effects(7) == 490 && seen == 7)
precondition(changing(4) == 582)
print(checksum(17), total([5], 9))
