class Counter {
    var value: Int
    init(_ value: Int) { self.value = value }
    var next: Int {
        value += 1
        return value
    }
}

final class Down: Counter {
    override var next: Int {
        value -= 1
        return value
    }
}

@inline(never)
func read(_ values: [Counter]) -> [Int] {
    values.map { $0.next }
}

let shared = Counter(10)
let values: [Counter] = [shared, Down(4), shared]
precondition(read([]).isEmpty)
precondition(read(values) == [11, 3, 12])
precondition(read(values) == [13, 2, 14])

@inline(never)
func replace(_ source: inout [Counter]) -> [Int] {
    let snapshot = source
    return snapshot.map { element in
        source.removeAll()
        return element.next
    }
}
var pending: [Counter] = [Counter(0), Down(-2), Counter(8)]
precondition(replace(&pending) == [1, -3, 9])
precondition(pending.isEmpty)

enum Stop: Error { case early }
@inline(never)
func partial(_ values: [Counter]) throws -> [Int] {
    try values.map { element in
        if element.value < 5 { throw Stop.early }
        return element.next
    }
}
let prior = shared.value
do {
    _ = try partial(values)
    preconditionFailure()
} catch {
    precondition(shared.value == prior + 1)
}
print("ok")
