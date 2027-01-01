import Darwin

struct Arc {
    let to: Int
    let capacity: Int
    var residual: Int
}

struct Network {
    var edges: [Arc] = []
    var outgoing: [[Int]]
    var level: [Int]
    var cursor: [Int]

    init(vertices: Int) {
        outgoing = Array(repeating: [], count: vertices)
        level = Array(repeating: -1, count: vertices)
        cursor = Array(repeating: 0, count: vertices)
    }

    // Forward and reverse arcs stay adjacent, even for parallel edges.
    mutating func connect(_ u: Int, _ v: Int, capacity: Int) {
        let i = edges.count
        outgoing[u].append(i)
        outgoing[v].append(i + 1)
        edges.append(Arc(to: v, capacity: capacity, residual: capacity))
        edges.append(Arc(to: u, capacity: 0, residual: 0))
    }

    mutating func buildLevels(source: Int, sink: Int) -> Bool {
        for i in level.indices {
            level[i] = -1
            cursor[i] = 0
        }
        var queue: [Int] = []
        queue.reserveCapacity(level.count)
        level[source] = 0
        queue.append(source)
        var head = 0
        while head < queue.count {
            let u = queue[head]
            head += 1
            for index in outgoing[u] {
                let edge = edges[index]
                if edge.residual > 0 && level[edge.to] == -1 {
                    level[edge.to] = level[u] + 1
                    queue.append(edge.to)
                }
            }
        }
        return level[sink] >= 0
    }

    mutating func send(_ u: Int, to sink: Int, limit: Int) -> Int {
        if u == sink { return limit }
        while cursor[u] < outgoing[u].count {
            let i = outgoing[u][cursor[u]]
            let edge = edges[i]
            if edge.residual > 0 && level[edge.to] == level[u] + 1 {
                let pushed = send(edge.to, to: sink, limit: min(limit, edge.residual))
                if pushed > 0 {
                    edges[i].residual -= pushed
                    edges[i ^ 1].residual += pushed
                    return pushed
                }
            }
            cursor[u] += 1
        }
        return 0
    }

    mutating func maxFlow(source: Int, sink: Int) -> Int {
        var flow = 0
        while buildLevels(source: source, sink: sink) {
            while true {
                let amount = send(source, to: sink, limit: Int.max)
                if amount == 0 { break }
                flow += amount
            }
        }
        return flow
    }

    // The final unsuccessful breadth-first search identifies the source side
    // of a cut. Audit every residual pair and the flow at intermediate nodes.
    func cut(source: Int, sink: Int, flow: Int) -> UInt64 {
        var balance = [Int](repeating: 0, count: level.count)
        var capacity = 0
        var digest: UInt64 = 1
        var i = 0
        while i < edges.count {
            let forward = edges[i]
            let reverse = edges[i + 1]
            let u = reverse.to
            let v = forward.to
            precondition(forward.residual + reverse.residual == forward.capacity)
            balance[u] -= reverse.residual
            balance[v] += reverse.residual
            if level[u] >= 0 && level[v] < 0 {
                capacity += forward.capacity
                digest = digest &* 65599 ^ UInt64(i)
            }
            i += 2
        }
        precondition(capacity == flow && balance[sink] == flow && balance[source] == -flow)
        for u in balance.indices where u != source && u != sink {
            precondition(balance[u] == 0)
        }
        return digest ^ UInt64(capacity)
    }
}

func distribution(width: Int, layers: Int, seed: UInt32) -> Network {
    let sink = width * layers + 1
    var network = Network(vertices: sink + 1)
    var state = seed
    for i in 0..<width {
        network.connect(0, i + 1, capacity: 8 + (i * 17) % 21)
        network.connect(sink - 1 - i, sink, capacity: 10 + (i * 11) % 19)
    }
    for layer in 0..<(layers - 1) {
        for i in 0..<width {
            let u = 1 + layer * width + i
            for link in 0..<5 {
                state = state &* 1664525 &+ 1013904223
                let target = link == 0 ? i : Int(state >> 16) % width
                let v = 1 + (layer + 1) * width + target
                network.connect(u, v, capacity: 1 + Int(state >> 24) % 13)
            }
        }
    }
    return network
}

@inline(never)
func allocate(_ rounds: Int) -> UInt64 {
    var digest: UInt64 = 23
    for r in 0..<rounds {
        var graph = distribution(width: 37 + r % 7, layers: 8, seed: UInt32(r + 41))
        let sink = graph.outgoing.count - 1
        let flow = graph.maxFlow(source: 0, sink: sink)
        precondition(flow > 0)
        digest = digest &* 257 ^ graph.cut(source: 0, sink: sink, flow: flow)
    }
    return digest
}

var start = timespec()
var end = timespec()
clock_gettime(CLOCK_MONOTONIC, &start)
let checksum = allocate(30)
clock_gettime(CLOCK_MONOTONIC, &end)
let elapsed = (end.tv_sec - start.tv_sec) * 1_000_000_000 + (end.tv_nsec - start.tv_nsec)
print("CHK=\(checksum) NS=\(elapsed)")
