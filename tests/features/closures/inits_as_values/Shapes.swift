final class Node {
    let id: Int
    init(_ id: Int) { self.id = id }
}

struct Point {
    let x: Int
    let y: Int
}

struct Even {
    let half: Int
    init?(_ number: Int) {
        guard number % 2 == 0 else { return nil }
        half = number / 2
    }
}

struct Wrapped<Value> {
    let all: [Value]
    init(_ value: Value) { all = [value] }
}
