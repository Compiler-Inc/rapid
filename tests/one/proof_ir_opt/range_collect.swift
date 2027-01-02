@inline(never)
func collect(_ first: Int, _ end: Int) -> [Int] {
    Array(first..<end)
}

@inline(never)
func distances(_ input: Range<Int>, _ step: Int) -> [Int] {
    input.map { ($0 &- input.lowerBound) &* step }
}

precondition(collect(7, 7).isEmpty)
precondition(collect(-2, 3) == [-2, -1, 0, 1, 2])
precondition(collect(Int.min, Int.min + 2) == [Int.min, Int.min + 1])
precondition(collect(Int.max - 2, Int.max) == [Int.max - 2, Int.max - 1])
precondition(distances(-3..<2, -4) == [0, -4, -8, -12, -16])
precondition(distances(0..<0, 3).isEmpty)
for n in 0..<65 {
    let reference = Array(repeatElement(1, count: n))
    precondition(collect(-4, n - 4).capacity == reference.capacity)
    precondition(distances(0..<n, 2).capacity == reference.capacity)
}

var history: [Int] = []
@inline(never)
func ordinals(_ input: Range<Int>) -> [UInt8] {
    input.map { value in
        history.append(value)
        return UInt8(history.count)
    }
}

let order = ordinals(11..<16)
precondition(history == [11, 12, 13, 14, 15] && order == [1, 2, 3, 4, 5])
var row = collect(0, 79)
let copy = row
row[17] = 1024
row.append(79)
precondition(copy.count == 79 && copy[17] == 17 && row[79] == 79)
print("ok")
