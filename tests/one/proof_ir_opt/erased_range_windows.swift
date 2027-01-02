@inline(never)
func require(_ condition: Bool) { precondition(condition) }

@inline(never)
func selections(_ start: Int, _ stop: Int, _ n: Int) -> [[Int]] {
    let source = AnyCollection(start..<stop).lazy
    var drop: [Int] = []
    var first: [Int] = []
    var last: [Int] = []
    var short: [Int] = []
    for x in source.dropFirst(n) { drop.append(x) }
    for x in source.prefix(n) { first.append(x) }
    for x in source.suffix(n) { last.append(x) }
    for x in source.dropLast(n) { short.append(x) }
    return [drop, first, last, short]
}

@inline(never)
func selectIterator(_ start: Int, _ stop: Int, _ n: Int) -> [Int] {
    let base = AnySequence((start..<stop).makeIterator()).lazy
    var result: [Int] = []
    for x in base.dropFirst(n) { result.append(x) }
    return result
}

@inline(never)
func selectPrefix(_ start: Int, _ stop: Int, _ n: Int) -> [Int] {
    var result: [Int] = []
    for x in AnySequence(start..<stop).prefix(n) { result.append(x) }
    return result
}

@inline(never)
func selectEnds(_ start: Int, _ stop: Int, _ n: Int) -> [[Int]] {
    let base = AnySequence(start..<stop)
    var head: [Int] = []
    var tail: [Int] = []
    for x in base.dropLast(n) { head.append(x) }
    for x in base.lazy.suffix(n) { tail.append(x) }
    let saved = base.suffix(n)
    var copied: [Int] = []
    for x in saved { copied.append(x) }
    require(saved == copied)
    return [head, tail, saved]
}

for lo in [Int.min, -512, -12, 0, 75, Int.max - 64] {
    for length in [0, 1, 2, 17, 64] {
        let hi = lo + length
        let values = Array(lo..<hi)
        for n in [0, 1, 2, 16, 63, 64, 65, 127] {
            let k = min(n, length)
            let result = selections(lo, hi, n)
            require(result[0] == Array(values[k...]))
            require(result[1] == Array(values[..<k]))
            require(result[2] == Array(values[(length - k)...]))
            require(result[3] == Array(values[..<(length - k)]))
            require(selectIterator(lo, hi, n) == result[0])
            require(selectPrefix(lo, hi, n) == result[1])
            let ends = selectEnds(lo, hi, n)
            require(ends[0] == result[3])
            require(ends[1] == result[2])
            require(ends[2] == result[2])
        }
    }
}

final class State {
    var next = 0
    var calls = 0
}

struct Once: Sequence, IteratorProtocol {
    let state: State
    mutating func next() -> Int? {
        state.calls += 1
        if state.next == 5 { return nil }
        state.next += 1
        return state.next
    }
}

let state = State()
let series = AnySequence(Once(state: state)).lazy.dropFirst(2)
var kept: [Int] = []
for x in series { kept.append(x) }
require(kept == [3, 4, 5])
require(state.next == 5)
require(state.calls == 6)

var advanced = (10..<18).makeIterator()
_ = advanced.next()
var rest: [Int] = []
for x in AnySequence(advanced).dropFirst(2) { rest.append(x) }
require(rest == [13, 14, 15, 16, 17])
