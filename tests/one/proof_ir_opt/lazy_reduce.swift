@inline(never)
func sumKept(_ data: [Int]) -> Int {
    data.lazy.filter { $0 & 1 != 0 }.map { $0 &* 3 }
        .filter { $0 > 0 }.map { $0 &+ 4 }
        .reduce(into: 7) { $0 &+= $1 }
}

@inline(never)
func sumSquares(_ data: [Int]) -> Int {
    data.lazy.map { $0 &* $0 }.reduce(into: 3) { $0 &+= $1 }
}

@inline(never)
func mappedSum(_ data: [Int]) -> Int {
    let mapped = data.lazy.map { $0 &+ 5 }
    return mapped.reduce(11, &+)
}

@inline(never)
func mappedProduct(_ data: [Int]) -> Int {
    data.lazy.filter { $0 != 0 }.map { 30 / $0 }.reduce(1, &*)
}

@inline(never)
func sumBytes(_ data: [UInt8]) -> Int {
    data.lazy.map { Int($0) + 1 }.filter { $0 > 5 }.reduce(into: 9) { $0 += $1 }
}

@inline(never)
func withPredicate(_ data: [Int], _ test: @escaping (Int) -> Bool) -> Int {
    data.lazy.filter(test).reduce(into: 5) { $0 &+= $1 }
}

@inline(never)
func condition(_ data: [Int], _ positive: Bool) -> Int {
    var values = data.lazy.filter { $0 > 0 }
    if !positive { values = data.lazy.filter { $0 < 0 } }
    return values.reduce(into: 0) { $0 += $1 }
}

let input = [-5, -1, 0, 1, 2, 7, 8, 13]
precondition(sumKept([]) == 7)
precondition(sumKept([-3, 2, 10]) == 7)
precondition(sumKept(input) == 82)
precondition(sumSquares(input) == 316)
precondition(mappedSum([]) == 11)
precondition(mappedSum(input) == 76)
precondition(mappedSum([Int.max, 1]) == Int.min + 21)
precondition(mappedProduct([0, 3, 5, 0]) == 60)
precondition(sumBytes([0, 2, 4, 15, 31, 255]) == 313)
precondition(condition(input, true) == 31 && condition(input, false) == -6)
var observed: [Int] = []
let sum = withPredicate(input) { value in
    observed.append(value)
    return value < 0
}
precondition(sum == -1 && observed == input)

enum Stop: Error { case found }
var visits = 0
do {
    _ = try input.lazy.map { $0 + 1 }.reduce(into: 0) { total, next in
        visits += 1
        if next == 2 { throw Stop.found }
        total += next
    }
    preconditionFailure()
} catch {
    precondition(visits == 4)
}
