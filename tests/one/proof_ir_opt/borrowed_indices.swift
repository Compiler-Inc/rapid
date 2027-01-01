// The collection stays unchanged when the iterator advances its position.
@inline(never)
func pack(_ rows: [[Int]], _ limit: Int) -> Int {
    let values = rows.joined()
    var result = 0
    var left = limit
    for i in values.indices {
        if left == 0 { break }
        let value = values[i]
        if value == 0 { continue }
        result = result * 10 + value
        left -= 1
    }
    return result
}

// Replacing the source must leave an existing iterator's snapshot intact.
@inline(never)
func drain(_ rows: inout [[Int]]) -> Int {
    let snapshot = rows.joined()
    var result = 0
    for i in snapshot.indices {
        rows = [[9]]
        result = result * 10 + snapshot[i]
    }
    return result
}

var data = [[], [1, 0], [], [], [2], [3, 4], []]
precondition(pack([], 3) == 0 && pack([[], []], 4) == 0)
precondition(pack(data, 0) == 0 && pack(data, 2) == 12)
precondition(pack(data, 10) == 1234)
precondition(drain(&data) == 10234)
precondition(pack(data, 10) == 9)

@inline(never)
func readBytes<C: Collection>(_ view: inout C) -> [UInt8] where C.Element == UInt8 {
    var result = [UInt8]()
    var cursor = view.startIndex
    while cursor < view.endIndex {
        let next = view.index(after: cursor)
        result.append(view[cursor])
        view.formIndex(after: &cursor)
        precondition(next == cursor)
    }
    return result
}

@inline(never)
func check(_ text: String) {
    let all = text.utf8
    let raw = Array(all)
    var view = all[...]
    precondition(readBytes(&view) == raw)
    if raw.count >= 2 {
        let lower = all.index(after: all.startIndex)
        let upper = all.index(before: all.endIndex)
        view = all[lower..<upper]
        precondition(readBytes(&view) == Array(raw[1..<(raw.count - 1)]))
        precondition(view.startIndex == lower && view.endIndex == upper)
    }
}

check("")
check("xy")
check("é🌲")
check("abcdefghijklmno")
check("abcdefghijklmnop")
check(String(repeating: "🌲ab\u{301}\0", count: 14))

@inline(never)
func walk<C: Collection>(_ view: inout C, from start: C.Index, count: Int) -> (C.Index, UInt8)
where C.Element == UInt8 {
    var p = start
    var last: UInt8 = 0
    for _ in 0..<count {
        last = view[p]
        view.formIndex(after: &p)
    }
    return (p, last)
}

let longText = "🌲" + String(repeating: "a", count: 32)
var large = longText.utf8[...]
let middle = longText.utf16.index(after: longText.utf16.startIndex)
let pair = walk(&large, from: middle, count: 1)
precondition(pair.0 == longText.utf8.index(after: longText.startIndex))
precondition(pair.1 == 0xf0)

@inline(never)
func takePrefix<C: Collection>(_ view: inout C, to end: C.Index) -> C?
where C.SubSequence == C {
    if view.isEmpty { return nil }
    let head = view.prefix(upTo: end)
    view = view.suffix(from: end)
    return head
}

@inline(never)
func split(_ text: String) -> (Substring.UTF8View, Substring.UTF8View) {
    var rest = text.utf8[...]
    let cut = rest.index(after: rest.startIndex)
    let head = takePrefix(&rest, to: cut)!
    return (head, rest)
}

let pieces = split(String(repeating: "éa", count: 30))
precondition(Array(pieces.0) == [0xc3])
precondition(pieces.1.count == 89 && pieces.1.first == 0xa9)

@inline(never)
func peekAndDrop<C: Collection>(_ view: inout C) -> UInt8?
where C.Element == UInt8, C.SubSequence == C {
    guard let first = view.first else { return nil }
    view = view.dropFirst()
    return first
}

var remaining = "é".utf8[...]
precondition(peekAndDrop(&remaining) == 0xc3)
precondition(peekAndDrop(&remaining) == 0xa9)
precondition(peekAndDrop(&remaining) == nil)
precondition(remaining.isEmpty)
