@inline(never)
func bounds<S: Sequence>(_ values: S) -> (S.Element?, S.Element?) where S.Element: Comparable {
    (values.min(), values.max())
}

@inline(never)
func prefix<S: Sequence>(_ elements: S, _ test: S) -> Bool where S.Element: Equatable {
    elements.starts(with: test)
}

let signed = bounds([Int.max, -3, Int.min, 6])
precondition(signed.0 == Int.min && signed.1 == Int.max)
let bytes = bounds([UInt8(212), 255, 1, 0])
precondition(bytes.0 == 0 && bytes.1 == 255)
let empty = bounds([Int]())
precondition(empty.0 == nil && empty.1 == nil)
precondition(prefix([1, 2, 3], [1, 2]))
precondition(!prefix([1, 2], [1, 2, 3]))

var trace: [Int] = []
struct Reversed: Comparable {
    let n: Int
    static func < (l: Self, r: Self) -> Bool {
        trace.append(l.n * 10 + r.n)
        return l.n > r.n
    }
    static func == (l: Self, r: Self) -> Bool {
        trace.append(l.n * 10 + r.n)
        return l.n == r.n
    }
}

let keys = [Reversed(n: 2), Reversed(n: 4), Reversed(n: 1)]
let pair = bounds(keys)
precondition(pair.0?.n == 4 && pair.1?.n == 1 && trace.count == 4)
trace.removeAll()
precondition(!prefix(keys, [Reversed(n: 2), Reversed(n: 1)]))
precondition(trace == [22, 41])
print(trace)

enum Stop: Error { case early }
@inline(never)
func checked(_ values: [Int]) throws -> Int? {
    try values.min { a, b in
        if a < 0 || b < 0 { throw Stop.early }
        return a < b
    }
}
do {
    _ = try checked([5, -1, 3])
    preconditionFailure()
} catch {
    print("stopped")
}
