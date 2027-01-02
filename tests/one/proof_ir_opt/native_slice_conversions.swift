@inline(never)
func view(_ values: [Int]) -> ArraySlice<Int> {
    ArraySlice(values)
}

@inline(never)
func materialize(_ values: ArraySlice<Int>) -> [Int] {
    Array(values)
}

@inline(never)
func require(_ condition: Bool) { precondition(condition) }

var base = [1, 3, 5, 7, 9, 11]
base.reserveCapacity(64)
let original = view(base)
let whole = materialize(original)
require(original.startIndex == 0 && original.endIndex == 6)
require(whole.capacity == base.capacity)
require(whole == base)
let middle = original[1..<5]
var copy = materialize(middle)
require(copy == [3, 5, 7, 9])
base[2] = 50
copy[1] = 17
require(whole[2] == 5 && middle[2] == 5)
require(base[2] == 50 && copy[1] == 17)
require(materialize(original[3..<3]).isEmpty)
require(materialize(view([])).isEmpty)

var shifted = middle
shifted.append(20)
shifted.removeFirst()
require(shifted.startIndex == 2)
require(materialize(shifted) == [5, 7, 9, 20])
require(materialize(shifted[3..<5]) == [7, 9])
var temporary = view(Array(1...5))
temporary[0] = -1
require(materialize(temporary) == [-1, 2, 3, 4, 5])

struct Item {
    let mark: UInt8
    let number: UInt64
    let amount: Double
}

@inline(never)
func items(_ part: ArraySlice<Item>) -> [Item] { Array(part) }

let rows = [Item(mark: 1, number: 3, amount: 7),
            Item(mark: 2, number: 4, amount: 8),
            Item(mark: 3, number: 5, amount: 9)]
let last = items(rows[1...])
require(last.count == 2 && last[0].number == 4 && last[1].amount == 9)
let words = [String(repeating: "hi", count: 16), "middle", "end"]
let text = Array(ArraySlice(words).dropFirst())
require(text == ["middle", "end"])
