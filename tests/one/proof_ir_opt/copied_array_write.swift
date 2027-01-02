@inline(never)
func require(_ condition: Bool) { precondition(condition) }

@inline(never)
func shift(_ value: Double, _ amount: Double) -> Double { value + amount }

@inline(never)
func position(_ index: Int, _ count: Int) -> Int { index % count }

@inline(never)
func writing(_ source: [Int], _ index: Int, _ value: Int) -> [Int] {
    var local = source
    local[position(index, source.count)] = value
    return local
}

struct Samples {
    var offsets: [Double]

    @inline(never)
    func shifted(_ scale: Double) -> [Double] {
        var result = offsets
        for i in 0..<offsets.count {
            result[i] = shift(offsets[i], scale)
        }
        return result
    }
}

struct Entry {
    var tag: UInt8
    var amount: Int
    var price: Double
}

@inline(never)
func replacing(_ entries: [Entry], _ index: Int, _ next: Entry) -> [Entry] {
    var copy = entries
    copy[position(index, entries.count)] = next
    return copy
}

@inline(never)
func patched(_ bytes: [UInt8], _ i: Int) -> [UInt8] {
    var copy = bytes
    copy[position(i, bytes.count)] = 1
    return copy
}

@inline(never)
func incremented(_ bytes: [UInt8], _ i: Int) -> [UInt8] {
    var copy = bytes
    copy[position(i, bytes.count)] &+= 1
    return copy
}

for count in 1...33 {
    let bytes = [UInt8](repeating: 0, count: count)
    let index = count / 2
    let copied = patched(bytes, index)
    let reference = incremented(bytes, index)
    require(copied == reference && copied.capacity == reference.capacity)
    require(bytes[index] == 0)
}

var values = [3, 5, 8, 13]
values.reserveCapacity(64)
let saved = values
let first = writing(values, 0, -1)
let last = writing(values, 3, -2)
require(first == [-1, 5, 8, 13])
require(last == [3, 5, 8, -2])
values[1] = 0
require(saved == [3, 5, 8, 13])
require(first[1] == 5 && last[1] == 5)
let data = Samples(offsets: [0.25, -1.5, 7.0])
let shifted = data.shifted(0.5)
require(shifted == [0.75, -1.0, 7.5])
require(data.offsets == [0.25, -1.5, 7.0])
require(Samples(offsets: []).shifted(2).isEmpty)
let small = Entry(tag: 1, amount: 3, price: 5.5)
let large = Entry(tag: 2, amount: 7, price: 4.0)
let entries = [small, large, small]
let changed = replacing(entries, 1, small)
require(entries[1].tag == 2 && entries[1].amount == 7)
require(changed[1].tag == 1 && changed[1].amount == 3)
require(changed[2].price == 5.5)
