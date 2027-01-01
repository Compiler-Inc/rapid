// A read of the old count must end before an insertion can invalidate it.
struct Store<T> {
    var entries: [T]
    var limit: Int { entries.count }

    mutating func record(_ item: T) -> Int {
        let index = limit
        entries.insert(item, at: index)
        return index
    }
}

@inline(never)
func populate<T>(_ target: inout Store<T>, _ items: [T]) -> Int {
    var indices = 0
    for item in items { indices += target.record(item) }
    return indices
}

var numbers = Store(entries: [-1, -2])
let saved = numbers
precondition(populate(&numbers, Array(0..<100)) == 5150)
precondition(saved.entries == [-1, -2])
precondition(numbers.limit == 102 && numbers.entries[101] == 99)

final class Entry {
    let id: Int
    init(_ id: Int) { self.id = id }
}
var objects = Store<Entry>(entries: [])
let kept = Entry(5)
precondition(populate(&objects, [Entry(3), kept, Entry(7)]) == 3)
precondition(objects.entries[1] === kept)

// An independent snapshot can remain live while the original is mutated.
@inline(never)
func snapshot(_ target: inout Store<Int>) -> (Int, Int) {
    let old = target
    target.entries.removeAll()
    return (old.limit, target.limit)
}
precondition(snapshot(&numbers) == (102, 0))
