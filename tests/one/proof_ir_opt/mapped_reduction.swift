nonisolated(unsafe) var events: [Int] = []
nonisolated(unsafe) var drops = 0

class Element {
    let n: Int
    init(_ x: Int) { n = x }
    deinit { drops += 1 }
    var value: Int {
        events.append(n)
        return n &* 5
    }
}

final class Derived: Element {
    override var value: Int {
        events.append(-n)
        return n &+ 1
    }
}

@inline(never)
func fold(_ input: [Element]) -> Int {
    let mapped = input.map { $0.value &+ 3 }
    return mapped.reduce(-11, &+)
}

@inline(never)
func direct(_ input: [Element]) -> Int {
    input.map { $0.value &- 1 }.reduce(17, &-)
}

@inline(never)
func temporary() -> Int {
    direct([Element(2), Derived(3)])
}

@inline(never)
func times(_ input: [Element], _ n: Int) -> Int {
    var sum = 0
    for _ in 0..<n {
        let mapped = input.map { $0.value }
        sum = sum &+ mapped.reduce(1, &*)
    }
    return sum
}

@inline(never)
func observed(_ input: [Element]) -> Int {
    let mapped = input.map { $0.value }
    return mapped.reduce(0) { a, b in
        events.append(b &+ 200)
        return a &+ b
    }
}

@inline(never)
func escape(_ input: [Element]) -> (Int, [Int]) {
    let mapped = input.map { $0.value }
    return (mapped.reduce(0, &+), mapped)
}

precondition(temporary() == 5 && drops == 2 && events == [2, -3])
events.removeAll()
let a: [Element] = [Element(2), Derived(3), Element(7)]
precondition(fold([]) == -11 && direct([]) == 17)
precondition(fold(a) == 47 && events == [2, -3, 7])
events.removeAll()
precondition(direct(a) == -29 && events == [2, -3, 7])
events.removeAll()
precondition(times(a, 2) == 2800 && events == [2, -3, 7, 2, -3, 7])
events.removeAll()
precondition(observed(a) == 49 && events == [2, -3, 7, 210, 204, 235])
events.removeAll()
let pair = escape(a)
precondition(pair.0 == 49 && pair.1 == [10, 4, 35] && events == [2, -3, 7])
print(pair)
