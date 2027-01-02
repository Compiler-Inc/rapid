@inline(never)
func require(_ condition: Bool) { precondition(condition) }

@inline(never)
func extend(_ dst: inout [Int], _ part: ArraySlice<Int>) {
    dst.append(contentsOf: part)
}

@inline(never)
func extend(_ dst: inout [Int], _ all: [Int]) {
    dst.append(contentsOf: all)
}

struct Entry {
    var tag: UInt8
    var value: UInt64
    var delta: Int
}

@inline(never)
func joined(_ a: [Entry], _ b: ArraySlice<Entry>) -> [Entry] {
    var result = a
    result.reserveCapacity(32)
    result.append(contentsOf: b)
    return result
}

let source = [7, 6, 5, 4, 3, 2, 1]
var dst = [8]
dst.reserveCapacity(64)
let room = dst.capacity
let part = source[1..<6]
extend(&dst, part[2..<5])
extend(&dst, part[5..<5])
extend(&dst, [2, 1])
require(dst == [8, 5, 4, 3, 2, 1])
require(dst.capacity == room)

let old = dst
extend(&dst, part)
require(old == [8, 5, 4, 3, 2, 1])
require(dst == old + [6, 5, 4, 3, 2])
var alias = [3, 4, 5]
alias.reserveCapacity(32)
extend(&alias, alias[1...])
extend(&alias, alias)
require(alias == [3, 4, 5, 4, 5, 3, 4, 5, 4, 5])

var shifted = source[3...]
shifted.append(0)
shifted.removeFirst()
var growing: [Int] = []
extend(&growing, shifted)
extend(&growing, Array(0..<200))
require(growing.count == 204)
require(Array(growing.prefix(5)) == [3, 2, 1, 0, 0])
require(growing.last == 199)
let entries = [Entry(tag: 1, value: 4, delta: 10),
               Entry(tag: 2, value: 9, delta: -100),
               Entry(tag: 3, value: 12, delta: 120)]
let result = joined(entries, entries[1...])
require(result.count == 5)
require(result[3].value == 9 && result[3].delta == -100 && result[4].tag == 3)

let words = [String(repeating: "z", count: 40), "head", "tail"]
var more = ["begin"]
more.reserveCapacity(32)
more.append(contentsOf: words[0..<2])
more.append(contentsOf: words.reversed())
require(more == ["begin", words[0], "head", "tail", "head", words[0]])
