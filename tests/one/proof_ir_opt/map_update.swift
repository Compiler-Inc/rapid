@inline(never)
func transform(_ input: [Int], _ rounds: Int) -> Int {
    var values = input
    var total = 0
    for _ in 0..<rounds {
        values = values.map { ($0 &* -3) &+ 2 }
        total = total &+ values.reduce(0, &+)
    }
    return total
}

@inline(never)
func reference(_ input: [Int], _ rounds: Int) -> Int {
    var values = input
    var sum = 0
    for _ in 0..<rounds {
        var result = [Int]()
        for x in values {
            let y = (x &* -3) &+ 2
            sum = sum &+ y
            result.append(y)
        }
        values = result
    }
    return sum
}

nonisolated(unsafe) var visits = 0

@inline(never)
func counting(_ input: [Int]) -> Int {
    var values = input
    values = values.map { x in
        visits += 1
        return x + visits
    }
    return values.reduce(0, &+)
}

@inline(never)
func expose(_ size: Int) -> [Int] {
    var values = [1, 2, 3]
    values.reserveCapacity(size)
    values = values.map { $0 &* 2 }
    return values
}

for n in [0, 1, 2, 17] {
    for original in [[], [1], [2, 9, -4], [Int.min, Int.max], Array(-23...28)] {
        let held = original
        let expected = reference(original, n)
        precondition(transform(original, n) == expected)
        precondition(original == held)
    }
}
let shared = [1, 4, 7]
precondition(transform(shared, 1) == -30)
precondition(shared == [1, 4, 7])
precondition(counting(shared) == 18 && visits == 3)
let result = expose(4096)
precondition(result == [2, 4, 6])
print(result, result.capacity, visits)
