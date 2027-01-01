struct Graph {
    var adj: [[Int]]

    init(n: Int) {
        self.adj = Array(repeating: [], count: n)
    }

    mutating func addEdge(_ u: Int, _ v: Int) {
        adj[u].append(v)
    }
}

@inline(never)
func countEdges(_ g: Graph, _ v: Int, _ ei: Int) -> Int {
    if ei < g.adj[v].count {
        return g.adj[v][ei]
    }
    return -1
}

@inline(never)
func buildAndCheck(_ n: Int) -> Int {
    var g = Graph(n: n)
    var st: UInt64 = 0x517CC1B727220A95
    for cur in 0..<n {
        let v = (cur + 1) % n
        g.addEdge(cur, v)
        if (cur & 1) == 0 {
            st = st &* 6364136223846793005 &+ 1442695040888963407
            let w = Int((st >> 32) % UInt64(n))
            g.addEdge(cur, w)
        }
    }
    var total = 0
    for i in 0..<n {
        let c = g.adj[i].count
        for e in 0..<c {
            let w = countEdges(g, i, e)
            if w < 0 || w >= n { return -999 }
            total += w
        }
    }
    return total
}

let r = buildAndCheck(64)
print(r)
