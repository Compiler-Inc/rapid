typealias Pair = (key: String, count: Int)

func swapped(_ value: (count: Int, key: String)) -> Pair { value }
func literal(_ n: Int) -> Pair { (count: n, key: "literal") }
func describe(_ pair: Pair) -> String { "\(pair.key)=\(pair.count)" }

func passed(_ n: Int) -> [String] {
    let value = (count: n, key: "value")
    let maybe: Pair? = value
    return [describe(value), describe((count: n + 1, key: "direct")), describe(maybe ?? ("none", 0))]
}

func listed() -> [Pair] {
    let last = (count: 3, key: "c")
    return [(count: 1, key: "a"), (key: "b", count: 2), last]
}

func inside() -> (flag: Bool, size: (w: Int, h: Int)) {
    let value = (size: (h: 2, w: 1), flag: true)
    return value
}

func turned<A, B>(_ value: (a: A, b: B)) -> (b: B, a: A) { value }

func moved() -> (Int, a: Int, Int) {
    let value = (a: 1, 2, 3)
    return value
}

func chosen(_ first: Bool) -> Pair {
    let one = (count: 1, key: "one"), two = (key: "two", count: 2)
    return first ? one : two
}

func unlabeled(_ make: @escaping (Int) -> (b: Int, a: Int)) -> (Int) -> (Int, Int) { make }
