let upward = sequence(first: -1) { $0 < 4 ? $0 + 2 : nil }
let downward = sequence(first: 10) { $0 > 0 ? $0 - 3 : nil }

@inline(never)
func interleave() -> [Int] {
    var left = upward.makeIterator()
    var right = downward.makeIterator()
    var result: [Int] = []
    while let x = left.next() {
        result.append(x)
        if let y = right.next() { result.append(y) }
    }
    while let y = right.next() { result.append(y) }
    return result
}

let both = interleave()
precondition(both == [-1, 10, 1, 7, 3, 4, 5, 1, -2])
precondition(Array(upward) == [-1, 1, 3, 5])

var seen: [Int] = []
let observed = sequence(first: 3) { x -> Int? in
    seen.append(x)
    return x > 1 ? x - 1 : nil
}
var a = observed.makeIterator()
var b = a
precondition(a.next() == 3 && a.next() == 2)
precondition(b.next() == 3 && b.next() == 2)
precondition(a.next() == 1 && a.next() == nil && a.next() == nil)
precondition(seen == [3, 3, 2, 1])

@inline(never)
func captured(_ step: Int) -> Int {
    var count = 0
    let numbers = sequence(first: 2) { x -> Int? in
        count += 1
        return count < 3 ? x + step : nil
    }
    let total = numbers.reduce(0, +)
    return total + count
}

precondition(captured(4) == 21 && captured(-1) == 6)
print(both, seen)
