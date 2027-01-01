import Darwin

struct PriorityQueue<Element> {
    private var heap: [Element]
    private let precedes: (Element, Element) -> Bool

    init(_ elements: [Element], before: @escaping (Element, Element) -> Bool) {
        heap = elements
        precedes = before
        var parent = heap.count / 2
        while parent > 0 {
            parent -= 1
            siftDown(parent)
        }
    }

    var first: Element? { heap.first }

    mutating func push(_ element: Element) {
        var child = heap.count
        heap.append(element)
        while child > 0 {
            let parent = (child - 1) / 2
            guard precedes(element, heap[parent]) else { break }
            heap[child] = heap[parent]
            child = parent
        }
        heap[child] = element
    }

    private mutating func siftDown(_ root: Int) {
        let element = heap[root]
        var parent = root
        while parent * 2 + 1 < heap.count {
            var child = parent * 2 + 1
            if child + 1 < heap.count && precedes(heap[child + 1], heap[child]) {
                child += 1
            }
            guard precedes(heap[child], element) else { break }
            heap[parent] = heap[child]
            parent = child
        }
        heap[parent] = element
    }

    mutating func pop() -> Element? {
        guard let first = heap.first else { return nil }
        let tail = heap.removeLast()
        if !heap.isEmpty {
            heap[0] = tail
            siftDown(0)
        }
        return first
    }
}

struct Job {
    let id: Int
    let arrival: Int
    let deadline: Int
    let priority: Int
    var remaining: Int
}

func makeJobs(_ count: Int) -> [Job] {
    var jobs: [Job] = []
    var seed: UInt32 = 709
    for i in 0..<count {
        seed = seed &* 1664525 &+ 1013904223
        let arrival = Int(seed >> 8) % (count * 10)
        let slack = 10 + Int(seed >> 20) % 90
        jobs.append(Job(id: i, arrival: arrival, deadline: arrival + slack,
                        priority: i % 7, remaining: 1 + Int(seed & 15)))
    }
    return jobs
}

// Dispatch preemptible jobs with a bounded time slice. Both queues have
// a total order, so jobs released in the same tick cannot scramble the result.
@inline(never)
func simulate(_ jobs: [Job], weights: [Int], quantum: Int) -> UInt64 {
    var pending = PriorityQueue(jobs) { left, right in
        if left.arrival != right.arrival { return left.arrival < right.arrival }
        return left.id < right.id
    }
    var ready = PriorityQueue<Job>([]) { left, right in
        let a = left.deadline - weights[left.priority]
        let b = right.deadline - weights[right.priority]
        return a == b ? left.id < right.id : a < b
    }

    var clock = 0
    var completed = 0
    var lateness = 0
    var trace: UInt64 = 17
    while completed < jobs.count {
        if ready.first == nil, let next = pending.first {
            clock = max(clock, next.arrival)
        }
        while let next = pending.first, next.arrival <= clock {
            ready.push(pending.pop()!)
        }
        var job = ready.pop()!
        let duration = min(job.remaining, quantum)
        clock += duration
        job.remaining -= duration
        trace = trace &* 131 &+ UInt64(job.id)
        if job.remaining == 0 {
            completed += 1
            lateness += max(0, clock - job.deadline)
        } else {
            ready.push(job)
        }
    }
    precondition(pending.first == nil && ready.first == nil)
    return trace ^ UInt64(lateness) ^ UInt64(clock)
}

func compareSchedules(_ jobs: [Job]) -> UInt64 {
    let strict = simulate(jobs, weights: [0, 0, 0, 0, 0, 0, 0], quantum: 5)
    let weighted = simulate(jobs, weights: [0, 1, 3, 7, 13, 21, 34], quantum: 3)
    precondition(strict != weighted)
    return strict &* 65599 ^ weighted
}

let jobs = makeJobs(12000)
var start = timespec()
var end = timespec()
clock_gettime(CLOCK_MONOTONIC, &start)
let checksum = compareSchedules(jobs)
clock_gettime(CLOCK_MONOTONIC, &end)
let elapsed = (end.tv_sec - start.tv_sec) * 1_000_000_000 + (end.tv_nsec - start.tv_nsec)
print("CHK=\(checksum) NS=\(elapsed)")
