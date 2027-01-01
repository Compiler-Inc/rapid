// Exercise insertion through an inout parameter and a stored property.
@inline(never)
func put<T>(_ item: T, at index: Int, in items: inout [T]) {
    items.insert(item, at: index)
}

final class List {
    var items: [Int] = []

    @inline(never)
    func add(_ value: Int, at index: Int) {
        items.insert(value, at: index)
    }
}

let list = List()
list.add(2, at: 0)
list.items.reserveCapacity(128)
list.add(0, at: 0)
list.add(1, at: 1)
list.add(3, at: list.items.count)
precondition(list.items == [0, 1, 2, 3])
let original = list.items
list.add(list.items[3], at: 1)
precondition(list.items == [0, 3, 1, 2, 3])
precondition(original == [0, 1, 2, 3])

// Both sides of the short suffix limit, with spare capacity.
for length in [0, 1, 2, 63, 64, 65, 96] {
    for index in [0, length / 2, length] {
        var bytes: [UInt8] = []
        bytes.reserveCapacity(length + 1)
        for i in 0..<length { bytes.append(UInt8(i)) }
        put(255, at: index, in: &bytes)
        precondition(bytes.count == length + 1)
        for i in bytes.indices {
            let expected = i == index ? 255 : (i < index ? i : i - 1)
            precondition(Int(bytes[i]) == expected)
        }
    }
}

struct Entry {
    let key: UInt64
    let tag: UInt8
}
var values = [Entry(key: 17, tag: 4), Entry(key: 23, tag: 5)]
values.reserveCapacity(8)
put(Entry(key: 31, tag: 2), at: 1, in: &values)
precondition(values[0].key == 17 && values[0].tag == 4)
precondition(values[1].key == 31 && values[1].tag == 2)
precondition(values[2].key == 23 && values[2].tag == 5)

var refs = [List(), list]
refs.reserveCapacity(8)
let first = refs[0]
put(list, at: 0, in: &refs)
precondition(refs.count == 3 && refs[0] === list && refs[1] === first && refs[2] === list)
