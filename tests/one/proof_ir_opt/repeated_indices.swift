// An order-dependent result exposes missed, reordered and duplicated steps.
@inline(never)
func fold(_ values: FlattenSequence<[[Int]]>, _ seed: Int) -> Int {
    var hash = seed
    for a in values.indices {
        for b in values.indices {
            let distance = values.distance(from: a, to: b)
            hash = (hash &* 131) &+ distance
        }
    }
    return hash
}

// This loop needs the index itself, even on subsequent traversals.
@inline(never)
func read(_ values: FlattenSequence<[[Int]]>) -> Int {
    var total = 0
    for a in values.indices {
        for b in values.indices {
            let distance = values.distance(from: a, to: b)
            total += values[b] * (distance + 1)
        }
    }
    return total
}

let rows = [[], [1, 2], [], [4], [6, 9], []]
var reference = 7
var weighted = 0
let elements = [1, 2, 4, 6, 9]
for i in 0..<5 {
    for j in 0..<5 {
        reference = (reference &* 131) &+ (j - i)
        weighted += elements[j] * (j - i + 1)
    }
}
precondition(fold([[], []].joined(), 7) == 7)
precondition(fold([[1]].joined(), 7) == 7 &* 131)
precondition(fold(rows.joined(), 7) == reference)
precondition(read(rows.joined()) == weighted)
