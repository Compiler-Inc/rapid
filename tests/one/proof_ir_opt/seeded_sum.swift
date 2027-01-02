@inline(never)
func total<S: Sequence>(_ input: S, _ seed: Int) -> Int where S.Element == Int {
    input.reduce(seed, &+)
}

@inline(never)
func closed(_ lo: Int, _ hi: Int, _ seed: Int) -> Int {
    var result = seed
    var x = lo
    while true {
        result = result &+ x
        if x >= hi { return result }
        x += 1
    }
}

@inline(never)
func walk(_ start: Int, _ end: Int, _ seed: Int, _ includeStart: Bool) -> Int {
    var first = includeStart
    var x = start
    var result = seed
    while true {
        let next: Int
        if first { next = x }
        else if x < end { next = x &+ 1 }
        else { return result }
        result = result &+ next
        first = false
        x = next
    }
}

let values = sequence(first: -23, next: { $0 < 141 ? $0 &+ 1 : nil })
precondition(total(values, Int.min) == closed(-23, 141, Int.min))
for n in 0...31 {
    for base in [Int.min, -15, 0, Int.max - 31] {
        let end = base + n
        let forward = sequence(first: base, next: { $0 < end ? $0 &+ 1 : nil })
        let seed = Int.max - n
        let expected = closed(base, end, seed)
        precondition(total(forward, seed) == expected)
        precondition(walk(base, end, seed, true) == expected)
        precondition(walk(base, end, seed, false) == expected &- base)
    }
}
let single = sequence(first: 17, next: { $0 < -1 ? $0 &+ 1 : nil })
precondition(total(single, 3) == 20)
let evens = sequence(first: 2, next: { $0 < 10 ? $0 &+ 2 : nil })
precondition(total(evens, 5) == 35)

nonisolated(unsafe) var calls = 0
let observed = sequence(first: 1) { x -> Int? in
    calls += 1
    return x < 20 ? x &+ 1 : nil
}
precondition(total(observed, 0) == 210 && calls == 20)
print(total(values, 13), calls)
