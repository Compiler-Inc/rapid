// With -g every kind of variable gets a type and a place: the object has to be written and must do the same.
struct Point {
    var x: Double, y: Double
    init(x: Double, y: Double) {
        let sum = x + y
        self.x = sum - y
        self.y = y
    }
    mutating func move(by d: Double) -> Double {
        let old = x
        x = old + d
        return old
    }
}

enum Shape {
    case circle(Double), rect(w: Double, h: Double), empty
    var area: Double {
        switch self {
        case .circle(let r): let square = r * r; return square * 3
        case .rect(let w, let h): return w * h
        case .empty: return 0
        }
    }
}

final class Node {
    let id: Int
    var next: Node?
    weak var back: Node?
    init(id: Int, next: Node?) { self.id = id; self.next = next; next?.back = self }
    deinit { let gone = id; print("bye", gone) }
    func count() -> Int {
        var n = 1
        var at = next
        while let node = at { n += 1; at = node.next }
        return n
    }
}

struct Failure: Error { let code: Int }

func risky(_ n: Int) throws -> Int {
    defer { let last = n; print("left", last) }
    if n > 2 { let code = n * 10; throw Failure(code: code) }
    if n == 2 { let twice = n * 2; return twice }
    let other = n + 1
    return other
}

func hidden(_ x: Int) -> Int {
    let y = x + 1
    do { let y = y * 10; let x = y; print(x, y) }
    for y in 0..<2 { let x = y; print(x) }
    return y
}

typealias Table = [String: [Int]]
func total(_ t: Table, _ limit: inout Int) -> Int {
    var all = 0
    for (name, list) in t { let part = list.reduce(0) { a, b in let c = a + b; return c }; all += part + name.count }
    limit -= all
    return all
}

func counter(from n: Int) -> () -> Int {
    var count = n
    let step = 2
    return { let before = count; count += step; return before }
}
