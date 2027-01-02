@inline(never)
func require(_ condition: Bool) { precondition(condition) }

@inline(never)
func window(_ values: [Int], _ range: Range<Int>) -> ArraySlice<Int> {
    values[range]
}

@inline(never)
func makeWindow(_ n: Int) -> ArraySlice<Int> {
    var values: [Int] = []
    for i in 0..<n { values.append(i * i) }
    return values[2..<(n - 1)]
}

struct Pixel {
    let tag: UInt8
    let x: Double
    let y: Double
}

@inline(never)
func middle(_ values: [Pixel], _ lower: Int, _ upper: Int) -> ArraySlice<Pixel> {
    values[lower..<upper]
}

let empty = window([], 0..<0)
require(empty.isEmpty && empty.startIndex == 0)
var base = [1, 3, 5, 7, 9, 11]
let tail = window(base, 6..<6)
require(tail.startIndex == 6 && tail.endIndex == 6)
var part = window(base, 2..<5)
let original = part
require(part.startIndex == 2 && part.endIndex == 5)
base[2] = 50
require(part[2] == 5 && base[2] == 50)
part[3] = 77
part.append(100)
require(base[3] == 7 && original[3] == 7)
require(Array(part) == [5, 77, 9, 100])
require(Array(original[3..<5]) == [7, 9])
require(Array(window(base, base.indices)) == base)
var escaped = makeWindow(8)
require(escaped[2] == 4 && escaped[6] == 36)
escaped.removeFirst()
require(escaped.startIndex == 3 && escaped[3] == 9)
let pixels = [Pixel(tag: 1, x: 2, y: -1), Pixel(tag: 2, x: 3, y: -2),
              Pixel(tag: 3, x: 4, y: -3)]
let region = middle(pixels, 1, 3)
require(region[1].tag == 2 && region[1].y == -2)
require(region.startIndex == 1 && region[2].x == 4)
