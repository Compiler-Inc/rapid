import Darwin

// A four-way min heap trades a wider child scan for shallower repair paths.
struct Frontier<Element: Comparable> {
    var items: [Element] = []

    mutating func insert(_ element: Element) {
        var position = items.count
        items.append(element)
        while position > 0 {
            let parent = (position - 1) / 4
            if !(element < items[parent]) { break }
            items[position] = items[parent]
            position = parent
        }
        items[position] = element
    }

    mutating func takeMinimum() -> Element? {
        if items.isEmpty { return nil }
        let minimum = items[0]
        let replacement = items.removeLast()
        if items.isEmpty { return minimum }
        var root = 0
        while true {
            let first = 4 * root + 1
            if first >= items.count { break }
            var best = first
            for i in (first + 1)..<min(items.count, first + 4) {
                if items[i] < items[best] { best = i }
            }
            if !(items[best] < replacement) { break }
            items[root] = items[best]
            root = best
        }
        items[root] = replacement
        return minimum
    }
}

struct Visit: Comparable {
    let vertex: Int
    let cost: Int
    let priority: Int

    static func < (lhs: Visit, rhs: Visit) -> Bool {
        if lhs.priority != rhs.priority { return lhs.priority < rhs.priority }
        if lhs.cost != rhs.cost { return lhs.cost > rhs.cost }
        return lhs.vertex < rhs.vertex
    }
}

struct Terrain {
    let width: Int
    let height: Int
    var toll: [Int] = []

    init(width: Int, height: Int) {
        self.width = width
        self.height = height
        var random: UInt32 = 23
        for y in 0..<height {
            for x in 0..<width {
                random = random &* 1664525 &+ 1013904223
                let edge = x == 0 || y == 0 || x == width - 1 || y == height - 1
                let wall = !edge && (random >> 24) < 47
                toll.append(wall ? 0 : 1 + Int((random >> 11) % 6))
            }
        }
    }

    func distance(_ a: Int, _ b: Int) -> Int {
        abs(a / width - b / width) + abs(a % width - b % width)
    }

    // With positive integer tolls the Manhattan estimate never overstates
    // the remaining cost. A zero estimate gives Dijkstra's algorithm.
    func route(from source: Int, to goal: Int, guided: Bool) -> (cost: Int, trace: UInt64) {
        var costs = [Int](repeating: Int.max, count: toll.count)
        var parent = [Int](repeating: -1, count: toll.count)
        var queue = Frontier<Visit>()
        costs[source] = 0
        queue.insert(Visit(vertex: source, cost: 0, priority: 0))
        var settled = 0
        let deltas = [-width, 1, width, -1]
        while let current = queue.takeMinimum() {
            let u = current.vertex
            if costs[u] != current.cost { continue }
            settled += 1
            if u == goal { break }
            for delta in deltas {
                let v = u + delta
                if v < 0 || v >= toll.count || toll[v] == 0 { continue }
                if abs(delta) == 1 && v / width != u / width { continue }
                let next = current.cost + toll[v]
                if next < costs[v] {
                    costs[v] = next
                    parent[v] = u
                    let estimate = guided ? distance(v, goal) : 0
                    queue.insert(Visit(vertex: v, cost: next, priority: next + estimate))
                }
            }
        }
        precondition(costs[goal] < Int.max)
        var trace = UInt64(settled)
        var p = goal
        var total = 0
        while p != source {
            let previous = parent[p]
            precondition(previous >= 0 && distance(previous, p) == 1)
            trace = trace &* 257 ^ UInt64(p)
            total += toll[p]
            p = previous
        }
        precondition(total == costs[goal])
        return (total, trace)
    }
}

@inline(never)
func navigate(_ terrain: Terrain) -> UInt64 {
    var checksum: UInt64 = 1
    for run in 0..<12 {
        let source = (run * 31 % terrain.height) * terrain.width
        let goal = terrain.toll.count - 1 - (run * 13 % terrain.width)
        let astar = terrain.route(from: source, to: goal, guided: true)
        let plain = terrain.route(from: source, to: goal, guided: false)
        precondition(astar.cost == plain.cost)
        checksum = checksum &* 31 ^ astar.trace
        checksum = checksum &* 65537 ^ plain.trace ^ UInt64(plain.cost)
    }
    return checksum
}

let terrain = Terrain(width: 78, height: 67)
var start = timespec()
var end = timespec()
clock_gettime(CLOCK_MONOTONIC, &start)
let checksum = navigate(terrain)
clock_gettime(CLOCK_MONOTONIC, &end)
let elapsed = (end.tv_sec - start.tv_sec) * 1_000_000_000 + (end.tv_nsec - start.tv_nsec)
print("CHK=\(checksum) NS=\(elapsed)")
