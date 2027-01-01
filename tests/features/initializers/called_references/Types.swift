struct Item {
    let label: String
    init(_ n: Int) { self.label = "n:\(n)" }
    init(_ s: String) { self.label = "s:\(s)" }
    init(tag n: Int) { self.label = "tn:\(n)" }
    init(tag s: String) { self.label = "ts:\(s)" }
}

struct Pair {
    let left: String
    let right: Int
    init(_ x: Int) { self.left = "one"; self.right = x }
    init(_ left: String, _ right: Int) { self.left = left; self.right = right }
}
