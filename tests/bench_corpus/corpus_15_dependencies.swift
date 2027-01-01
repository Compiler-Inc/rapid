import Darwin

// A schedule contains a valid order or a concrete closed walk witnessing
// why some tasks could not be placed. No dependency sets are iterated.
enum Schedule {
    case ordered([Int])
    case cycle([Int])
}

struct Frame {
    let vertex: Int
    var next: Int
}

struct Dependencies {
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

    func schedule() -> Schedule {
        var degrees = incoming
        var ready: [Int] = []
        ready.reserveCapacity(edges.count)
        for v in degrees.indices where degrees[v] == 0 { ready.append(v) }
        var head = 0
        while head < ready.count {
            let u = ready[head]
            head += 1
            for v in edges[u] {
                degrees[v] -= 1
                if degrees[v] == 0 { ready.append(v) }
            }
        }
        if ready.count == edges.count { return .ordered(ready) }
        return .cycle(findCycle(degrees))
    }

    func findCycle(_ degrees: [Int]) -> [Int] {
        var color = [UInt8](repeating: 0, count: edges.count)
        var stack: [Frame] = []
        for start in edges.indices {
            if degrees[start] == 0 || color[start] != 0 { continue }
            stack.append(Frame(vertex: start, next: 0))
            color[start] = 1
            while let frame = stack.last {
                let u = frame.vertex
                if frame.next == edges[u].count {
                    color[u] = 2
                    stack.removeLast()
                    continue
                }
                let v = edges[u][frame.next]
                let top = stack.count - 1
                stack[top].next += 1
                if color[v] == 1 {
                    var path = [v]
                    var i = stack.count
                    repeat {
                        i -= 1
                        path.append(stack[i].vertex)
                    } while stack[i].vertex != v
                    return Array(path.reversed())
                }
                if color[v] == 0 {
                    color[v] = 1
                    stack.append(Frame(vertex: v, next: 0))
                }
            }
        }
        return []
    }

    func criticalPath(_ order: [Int]) -> UInt64 {
        var finish = [Int](repeating: 0, count: edges.count)
        var done = [Bool](repeating: false, count: edges.count)
        var digest: UInt64 = 0
        for u in order {
            precondition(!done[u])
            done[u] = true
            finish[u] += 1 + u % 11
            for v in edges[u] {
                precondition(!done[v])
                finish[v] = max(finish[v], finish[u])
            }
            digest = digest &* 131 ^ UInt64(u + finish[u])
        }
        precondition(order.count == edges.count)
        return digest ^ UInt64(finish.max()!)
    }

    func checkCycle(_ walk: [Int]) -> UInt64 {
        precondition(walk.count > 1 && walk.first == walk.last)
        var digest: UInt64 = 7
        for i in 1..<walk.count {
            precondition(edges[walk[i - 1]].contains(walk[i]))
            digest = digest &* 65537 &+ UInt64(walk[i])
        }
        return digest
    }
}

func makeTasks(_ count: Int, salt: Int) -> Dependencies {
    var graph = Dependencies(count: count)
    for v in 1..<count {
        if v >= 5 { graph.add(v - 5, v) }
        graph.add(((v * 43 + salt) % 7919) % v, v)
        if v > 13 { graph.add(v - 13, v) }
        if v > 97 && v % 3 == 0 { graph.add(v - 97, v) }
    }
    return graph
}

@inline(never)
func planBatches(_ size: Int) -> UInt64 {
    var digest: UInt64 = 0
    for batch in 0..<18 {
        var graph = makeTasks(size, salt: 557 + 13 * batch)
        if case .ordered(let order) = graph.schedule() {
            digest = digest &* 31 ^ graph.criticalPath(order)
        } else {
            preconditionFailure("forward graph contained a cycle")
        }

        let first = size / 4 + batch
        graph.add(first + 5 * (60 + batch), first)
        if case .cycle(let walk) = graph.schedule() {
            digest = digest &* 257 ^ graph.checkCycle(walk)
        } else {
            preconditionFailure("back edge was ignored")
        }
    }
    return digest
}

var start = timespec()
var end = timespec()
clock_gettime(CLOCK_MONOTONIC, &start)
let checksum = planBatches(2400)
clock_gettime(CLOCK_MONOTONIC, &end)
let elapsed = (end.tv_sec - start.tv_sec) * 1_000_000_000 + (end.tv_nsec - start.tv_nsec)
print("CHK=\(checksum) NS=\(elapsed)")
