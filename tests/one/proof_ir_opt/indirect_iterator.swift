protocol Reading {
    func read() -> Int
}

struct Small: Reading {
    var x: Int
    func read() -> Int { x }
}

struct Wide: Reading {
    var values: [Int]
    var start: Int
    var scale: Int
    var offset: Int
    func read() -> Int { values[start] * scale + offset }
}

final class Source: Reading {
    let value: Int
    init(_ value: Int) { self.value = value }
    func read() -> Int { value }
}

@inline(never)
func observations(_ input: [any Reading]) -> [Int] {
    var result: [Int] = []
    for value in input { result.append(value.read()) }
    return result
}

@inline(never)
func total(_ input: [any Reading]) -> Int {
    var sum = 0
    for entry in input { sum &+= entry.read() }
    return sum
}

@inline(never)
func snapshot(_ data: inout [any Reading]) -> [any Reading] {
    var result: [any Reading] = []
    for entry in data {
        result.append(entry)
        if result.count == 1 { data.removeAll() }
    }
    return result
}

let large = Wide(values: [3, 4, 8], start: 1, scale: 10, offset: -7)
var input: [any Reading] = [Small(x: 9), large, Source(11), Small(x: -14)]
precondition(observations([]).isEmpty)
precondition(total([]) == 0)
precondition(total(input) == 39)
precondition(observations(input) == [9, 33, 11, -14])
let saved = snapshot(&input)
precondition(input.isEmpty)
precondition(total(saved) == 39)
precondition(observations(saved) == [9, 33, 11, -14])
