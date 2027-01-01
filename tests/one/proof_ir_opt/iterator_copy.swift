@inline(never)
func collect<S: Sequence>(_ source: S) -> [S.Element] {
    Array(source)
}

struct Rows: Sequence {
    let storage: [Int]
    func makeIterator() -> IndexingIterator<[Int]> {
        storage.makeIterator()
    }
}

@inline(never)
func verify(_ values: [Int]) {
    let rows = Rows(storage: values)
    var result = collect(rows)
    precondition(result == values)
    if !values.isEmpty {
        result[0] ^= 1
        precondition(result[0] != rows.storage[0])
    }
    let backward = rows.reversed()
    for i in values.indices { precondition(backward[i] == values[values.count - i - 1]) }
}
verify([])
verify([5])
verify([11, -2, 77, 12, 28])
verify(Array(0..<512))

// Returning the same iterator type does not prove that all elements are read.
struct Tail: Sequence {
    let storage: [Int]
    func makeIterator() -> IndexingIterator<[Int]> {
        var cursor = storage.makeIterator()
        _ = cursor.next()
        return cursor
    }
}
precondition(collect(Tail(storage: [2, 5, 11])) == [5, 11])

var setups = 0
struct Observed: Sequence {
    let storage: [Int]
    func makeIterator() -> IndexingIterator<[Int]> {
        setups += 1
        return storage.makeIterator()
    }
}
precondition(collect(Observed(storage: [9, 0])) == [9, 0])
precondition(setups == 1)

var estimates = 0
struct Estimated: Sequence {
    let storage: [Int]
    var underestimatedCount: Int {
        estimates += 1
        return 0
    }
    func makeIterator() -> IndexingIterator<[Int]> {
        storage.makeIterator()
    }
}
precondition(collect(Estimated(storage: [10, 20, 30])) == [10, 20, 30])
precondition(estimates > 0)

var copies = 0
struct Instrumented: Sequence {
    let storage: [Int]
    func makeIterator() -> IndexingIterator<[Int]> {
        storage.makeIterator()
    }
    func _copyToContiguousArray() -> ContiguousArray<Int> {
        copies += 1
        return ContiguousArray(storage)
    }
}
precondition(collect(Instrumented(storage: [44, 55])) == [44, 55])
precondition(copies == 1)
