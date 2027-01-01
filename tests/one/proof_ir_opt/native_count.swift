// The upper bound reflects the current count, including for a shared buffer.
enum Mark { case missing, value(Int) }
final class Box {}

@inline(never)
func limit<T>(_ values: [T]) -> Int {
    values.endIndex
}

@inline(never)
func boundaries(_ values: [[Mark]]) -> Int {
    var sum = values.endIndex
    for row in values {
        sum += row.endIndex
    }
    return sum
}

var row: [Mark] = []
precondition(limit(row) == 0)
row.reserveCapacity(11)
precondition(boundaries([row]) == 1)
row.append(.missing)
let shared = row
row.append(.value(42))
precondition(limit(row) == 2 && limit(shared) == 1)
precondition(boundaries([[], row, shared, []]) == 7)
row.removeAll(keepingCapacity: true)
precondition(boundaries([row, shared]) == 3)
precondition(limit([Box(), Box()]) == 2)

// An ordinary method with the same input and output types can have effects.
var calls = 0
@inline(never)
func shifted(_ values: [Mark]) -> Int {
    calls += 1
    return values.endIndex + 3
}
precondition(shifted(shared) == 4 && calls == 1)
