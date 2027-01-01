// A full traversal gives each index a position, even across empty rows.
@inline(never)
func check(_ values: FlattenSequence<[[Int]]>, _ count: Int) {
    var i = 0
    for a in values.indices {
        var j = 0
        for b in values.indices {
            let forward = values.distance(from: a, to: b)
            let backward = values.distance(from: b, to: a)
            precondition(forward == j - i && backward == i - j)
            j += 1
        }
        precondition(j == count)
        i += 1
    }
    precondition(i == count)
}

// A slice of the indices starts at a different position.
@inline(never)
func shifted(_ values: FlattenSequence<[[Int]]>) {
    var i = 0
    for a in values.indices {
        var j = 1
        for b in values.indices.dropFirst() {
            let steps = values.distance(from: a, to: b)
            precondition(steps == j - i)
            j += 1
        }
        i += 1
    }
}

var calls = 0
struct Observed: BidirectionalCollection {
    struct Index: Comparable {
        let offset: Int
        static func < (a: Index, b: Index) -> Bool { a.offset < b.offset }
    }
    var startIndex: Index { Index(offset: 0) }
    var endIndex: Index { Index(offset: 3) }
    subscript(i: Index) -> Int { i.offset }
    func index(after i: Index) -> Index { Index(offset: i.offset + 1) }
    func index(before i: Index) -> Index { Index(offset: i.offset - 1) }
    func distance(from a: Index, to b: Index) -> Int {
        calls += 1
        return b.offset - a.offset
    }
}

@inline(never)
func observe(_ values: Observed) {
    for a in values.indices {
        for b in values.indices {
            let steps = values.distance(from: a, to: b)
            precondition(steps == b.offset - a.offset)
        }
    }
}

let rows = [[], [1, 2], [], [], [3], [4, 5, 6], []]
check([[], []].joined(), 0)
check([[1]].joined(), 1)
check(rows.joined(), 6)
shifted(rows.joined())
observe(Observed())
precondition(calls == 9)
