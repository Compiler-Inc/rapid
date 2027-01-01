// Identical representations are sufficient for equality. Different storage,
// normalization or slice indices still require the element comparisons.
@inline(never)
func compare<T: Comparable>(_ lhs: [T], _ rhs: [T]) -> Int {
    var mask = 0
    if lhs.lexicographicallyPrecedes(rhs) { mask += 1 }
    if lhs.starts(with: rhs) { mask += 2 }
    if lhs.elementsEqual(rhs) { mask += 4 }
    return mask
}

let left = "a long prefix with spaces/é/the end"
let right = "different/e\u{301}/a different end"
let a = left.split(separator: "/")[1]
let b = right.split(separator: "/")[1]
let c = "a different long prefix/z/more".split(separator: "/")[1]
let empty: [Substring] = []
let first = [a, c]
let extended = first + [a]
precondition(compare(empty, empty) == 6)
precondition(compare(empty, first) == 1)
precondition(compare(first, empty) == 2)
precondition(compare(first, first) == 6)
precondition(compare(first, extended) == 1)
precondition(compare(extended, first) == 2)
precondition(compare(first, [b, c]) == 6)
precondition(compare([a, a], [b, c]) == 0)
precondition(compare([a, c], [b, a]) == 1)
precondition(compare(["é", "Z"], ["e\u{301}", "Z"]) == 6)
precondition(compare([1, -2, 3], [1, -2, 4]) == 1)
let nan = [Double.nan]
precondition(compare(nan, nan) == 0)

// Identical array storage must not suppress user-defined comparisons.
struct Key: Comparable {
    var n: Int
    static var comparisons = 0
    static func < (a: Key, b: Key) -> Bool {
        comparisons += 1
        return a.n < b.n
    }
}
let keys = [Key(n: 3), Key(n: 4)]
precondition(compare(keys, keys) == 6)
precondition(Key.comparisons > 0)

var visits = 0
let matches = first.elementsEqual(first) { _, _ in
    visits += 1
    return false
}
precondition(!matches && visits == 1)
precondition([UInt64.max, 1].starts(with: [UInt64.max]))
precondition(![Int64(-1), 2].elementsEqual([-1, 3]))
