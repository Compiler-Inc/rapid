// Multi-payload enum with 260 cases + nested tuples + class refs + Optionals
final class Box { let x: Int; init(_ x: Int) { self.x = x } }

enum BigTag {
    case c0(Int), c1(String), c2(Bool), c3(Box), c4(Double, Int8)
    case c5, c6, c7, c8, c9, c10, c11, c12, c13, c14, c15, c16
    case c17(Box, Box), c18([Int]), c19(Int?)
}

func describe(_ t: BigTag) -> String {
    switch t {
    case .c0(let n): return "0:\(n)"
    case .c1(let s): return "1:\(s)"
    case .c2(let b): return "2:\(b)"
    case .c3(let o): return "3:\(o.x)"
    case .c4(let d, let i): return "4:\(d),\(i)"
    case .c17(let a, let b): return "17:\(a.x)+\(b.x)"
    case .c18(let xs): return "18:\(xs.reduce(0, +))"
    case .c19(let o): return "19:\(o ?? -1)"
    default: return "other"
    }
}

let list: [BigTag?] = [
    nil, .c0(7), .c1("ok"), .c2(true), .c3(Box(5)), .c4(1.5, -3),
    .c10, .c17(Box(2), Box(8)), .c18([1, 2, 3, 4]), .c19(nil), .c19(99)
]
print(list.map { $0.map(describe) ?? "NIL" }.joined(separator: " | "))

// Nested optional of indirect enum
indirect enum Node {
    case leaf(Int)
    case branch(Node, Node)
}
let nopt: Node?? = .some(.some(.branch(.leaf(3), .branch(.leaf(4), .leaf(5)))))
func sumNode(_ n: Node) -> Int {
    switch n {
    case .leaf(let x): return x
    case .branch(let l, let r): return sumNode(l) + sumNode(r)
    }
}
if case .some(.some(let n)) = nopt { print("node=\(sumNode(n))") }
