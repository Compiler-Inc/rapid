struct GraphData {
    var adj: [[Int]]
}

@inline(never)
func sumEdges(_ g: GraphData) -> Int64 {
    var total: Int64 = 0
    for u in 0..<g.adj.count {
        let deg = g.adj[u].count
        for e in 0..<deg {
            total &+= Int64(g.adj[u][e])
        }
        for v in g.adj[u] {
            total &+= Int64(v &* 3)
        }
    }
    return total
}

@inline(never)
func runGraphCheck() -> Int64 {
    let g = GraphData(adj: [[1, 2, 3], [2, 4], [], [0, 1, 4], [2]])
    let s1 = sumEdges(g)
    var g2 = g
    g2.adj[0].append(10)
    let s2 = sumEdges(g)
    let s3 = sumEdges(g2)
    return s1 &+ s2 &* 10 &+ s3 &* 100
}
