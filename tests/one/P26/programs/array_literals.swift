// Array literals: empty, of values, of references, of generic elements, nested, and with an element that throws.

struct Stop: Error { let at: Int }

final class Token {
    let id: Int
    init(_ id: Int) { self.id = id }
    deinit { print("token \(id) gone") }
}

func step(_ n: Int, failing: Int) throws -> Token {
    if n == failing { throw Stop(at: n) }
    return Token(n)
}

func three(failing: Int) {
    do {
        let tokens = [try step(1, failing: failing), try step(2, failing: failing), try step(3, failing: failing)]
        print("made", tokens.map { $0.id })
    } catch { print("caught", error) }
}

func pair<T>(_ a: T, _ b: T) -> [T] { [a, b] }

let empty: [Int] = []
print(empty.count, [1, 2, 3], ["a", "b"], [1.5, -2])
print([[1], [], [2, 3]], [(1, "x"), (2, "y")].count)
print(pair(1, 2), pair("p", "q"), pair(nil, 4 as Int?).count)
var grown = [10]
grown += [20, 30]
grown.append(contentsOf: [40])
print(grown, Set([1, 1, 2]).count, ["k": [1, 2]]["k"] ?? [])
three(failing: 0)
three(failing: 3)
three(failing: 1)
