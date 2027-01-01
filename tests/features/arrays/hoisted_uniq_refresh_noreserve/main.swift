// Regression test: unreserved array growing across reallocations inside a nested
// loop must refresh the hoisted (is_unique, base, count, cap) slots from the new
// storage rather than having reuse_hoisted_uniq_flags rewrite the refresh trampoline.
struct Graph {
    var edges: [[Int]]
    var incoming: [Int]

    init(count: Int) {
        edges = Array(repeating: [], count: count)
        incoming = Array(repeating: 0, count: count)
    }

    mutating func add(_ u: Int, _ v: Int) {
        edges[u].append(v)
        incoming[v] += 1
    }

    func orderChecksum() -> Int {
        var degrees = incoming
        var ready: [Int] = []
        for v in degrees.indices where degrees[v] == 0 {
            ready.append(v)
        }
        var head = 0
        var sum = 0
        while head < ready.count {
            let u = ready[head]
            head += 1
            sum = sum &* 131 &+ u
            for v in edges[u] {
                degrees[v] -= 1
                if degrees[v] == 0 {
                    ready.append(v)
                }
            }
        }
        return ready.count == edges.count ? sum : -1
    }
}

var g = Graph(count: 64)
for v in 1..<64 {
    g.add(0, v)
    if v >= 3 { g.add(v - 3, v) }
    if v >= 7 { g.add(v - 7, v) }
}
print(g.orderChecksum())
