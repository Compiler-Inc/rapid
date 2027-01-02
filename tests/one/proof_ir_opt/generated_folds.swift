@inline(never)
func generated(_ start: Int, _ rounds: Int) -> Int {
    let values = sequence(first: start) { $0 > 1 ? $0 - 1 : nil }
    var score = 0
    for _ in 0..<rounds {
        let terms = values.lazy.map { $0 &* 3 }
        score = score &+ terms.reduce(-1, &+)
    }
    return score
}
precondition(generated(4, 5) == 145)
precondition(generated(-3, 2) == -20)

var calls = 0
@inline(never)
func stateful(_ rounds: Int) -> Int {
    let values = sequence(first: 2) { x -> Int? in
        calls += 1
        return x == 1 ? nil : x - 1
    }
    var score = 0
    for _ in 0..<rounds {
        let terms = values.lazy.map { $0 &* 3 }
        score = score &+ terms.reduce(-1, &+)
    }
    return score
}
precondition(stateful(7) == 56 && calls == 14)

@inline(never)
func erased(_ input: [Int], _ rounds: Int) -> Int {
    let values = AnyCollection(input)
    var score = 0
    for _ in 0..<rounds {
        let terms = values.map { $0 &- 2 }
        score = score &+ terms.reduce(0, &+)
    }
    return score
}
precondition(erased([4, 7, 1], 3) == 18)

struct Observed: Collection {
    var startIndex: Int { 0 }
    var endIndex: Int { 3 }
    func index(after i: Int) -> Int { i + 1 }
    subscript(i: Int) -> Int {
        calls += 1
        return i
    }
}

@inline(never)
func readEachTime(_ rounds: Int) -> Int {
    let values = AnyCollection(Observed())
    var score = 0
    for _ in 0..<rounds {
        let terms = values.map { $0 &- 2 }
        score = score &+ terms.reduce(0, &+)
    }
    return score
}
calls = 0
precondition(readEachTime(4) == -12 && calls == 12)
print("ok")
