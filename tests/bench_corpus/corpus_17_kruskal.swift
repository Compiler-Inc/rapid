import Darwin

struct DisjointSet {
    // Roots carry negative sizes. Every other entry points to a parent.
    var links: [Int]
    var components: Int

    init(_ count: Int) {
        links = Array(repeating: -1, count: count)
        components = count
    }

    mutating func find(_ item: Int) -> Int {
        var root = item
        while links[root] >= 0 { root = links[root] }
        var v = item
        while v != root {
            let next = links[v]
            links[v] = root
            v = next
        }
        return root
    }

    mutating func join(_ a: Int, _ b: Int) -> Bool {
        var left = find(a)
        var right = find(b)
        if left == right { return false }
        if links[left] > links[right] { swap(&left, &right) }
        let size = links[left] + links[right]
        links[left] = size
        links[right] = left
        components -= 1
        return true
    }
}

struct Edge {
    let a: Int
    let b: Int
    let weight: Int

    func precedes(_ other: Edge) -> Bool {
        if weight != other.weight { return weight < other.weight }
        if a != other.a { return a < other.a }
        return b < other.b
    }
}

struct Tree {
    var total = 0
    var chosen: [Edge] = []

    mutating func add(_ edge: Edge) {
        total += edge.weight
        chosen.append(edge)
    }

    func signature() -> UInt64 {
        var digest = UInt64(total)
        for edge in chosen {
            digest = digest &* 16777619 ^ UInt64(edge.a * 31 + edge.b)
            digest = digest &* 257 &+ UInt64(edge.weight)
        }
        return digest
    }
}

func candidates(_ count: Int, seed: UInt32) -> [Edge] {
    var edges: [Edge] = []
    edges.reserveCapacity(count * 7)
    var random = seed
    for i in 0..<count {
        for link in 0..<7 {
            random = random &* 1664525 &+ 1013904223
            // A ring guarantees connectivity even when shortcuts repeat.
            let neighbor = link == 0 ? (i + 1) % count : Int(random >> 12) % count
            if neighbor == i { continue }
            let cost = 1 + Int(random >> 24)
            edges.append(Edge(a: min(i, neighbor), b: max(i, neighbor), weight: cost))
        }
    }
    return edges
}

func kruskal(_ edges: [Edge], vertices: Int) -> Tree {
    var sets = DisjointSet(vertices)
    var tree = Tree()
    for edge in edges.sorted(by: { $0.precedes($1) }) {
        if sets.join(edge.a, edge.b) {
            tree.add(edge)
            if sets.components == 1 { break }
        }
    }
    let root = sets.find(0)
    precondition(sets.links[root] == -vertices && tree.chosen.count == vertices - 1)
    return tree
}

// A small independent cut-based solver checks optimality on tie-heavy inputs.
func prim(_ edges: [Edge], vertices: Int) -> Int {
    var cost = [Int](repeating: Int.max, count: vertices)
    var visited = [Bool](repeating: false, count: vertices)
    var total = 0
    cost[0] = 0
    for _ in 0..<vertices {
        var best = -1
        for i in cost.indices where !visited[i] {
            if best < 0 || cost[i] < cost[best] { best = i }
        }
        visited[best] = true
        total += cost[best]
        for edge in edges {
            if edge.a == best { cost[edge.b] = min(cost[edge.b], edge.weight) }
            if edge.b == best { cost[edge.a] = min(cost[edge.a], edge.weight) }
        }
    }
    return total
}

@inline(never)
func buildTrees(_ count: Int) -> UInt64 {
    var checksum: UInt64 = 9
    for index in 0..<count {
        let size = index < 3 ? 96 : 1400 + index * 17
        let edges = candidates(size, seed: UInt32(index + 7))
        let tree = kruskal(edges, vertices: size)
        if index < 3 { precondition(tree.total == prim(edges, vertices: size)) }
        checksum = checksum &* 65537 ^ tree.signature()
    }
    return checksum
}

var start = timespec()
var end = timespec()
clock_gettime(CLOCK_MONOTONIC, &start)
let checksum = buildTrees(11)
clock_gettime(CLOCK_MONOTONIC, &end)
let elapsed = (end.tv_sec - start.tv_sec) * 1_000_000_000 + (end.tv_nsec - start.tv_nsec)
print("CHK=\(checksum) NS=\(elapsed)")
