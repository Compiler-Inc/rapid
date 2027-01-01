import Darwin

struct Deque<Element> {
    private var storage: [Element?] = [nil, nil, nil, nil]
    private var head = 0
    private(set) var count = 0

    private func index(_ offset: Int) -> Int {
        (head + offset) & (storage.count - 1)
    }

    private mutating func makeRoom() {
        guard count == storage.count else { return }
        var next = [Element?](repeating: nil, count: count * 2)
        for i in 0..<count { next[i] = storage[index(i)] }
        storage = next
        head = 0
    }

    var first: Element? {
        count == 0 ? nil : storage[head]
    }

    var last: Element? {
        count == 0 ? nil : storage[index(count - 1)]
    }

    mutating func append(_ item: Element) {
        makeRoom()
        let slot = index(count)
        storage[slot] = item
        count += 1
    }

    mutating func prepend(_ item: Element) {
        makeRoom()
        head = index(-1)
        storage[head] = item
        count += 1
    }

    @discardableResult
    mutating func popFirst() -> Element? {
        guard count > 0 else { return nil }
        let value = storage[head]
        storage[head] = nil
        head = index(1)
        count -= 1
        return value
    }

    @discardableResult
    mutating func popLast() -> Element? {
        guard count > 0 else { return nil }
        count -= 1
        let slot = index(count)
        let value = storage[slot]
        storage[slot] = nil
        return value
    }
}

struct Reading {
    let time: Int
    let level: Int
}

// Maintain monotone queues for rolling extrema. Out-of-band readings
// get expedited delivery in the downstream notification queue.
struct Monitor {
    let width: Int
    var low = Deque<Reading>()
    var high = Deque<Reading>()
    var notifications = Deque<Int>()
    var digest: UInt64 = 0

    mutating func observe(_ next: Reading) {
        let expiry = next.time - width
        while let item = low.first, item.time <= expiry { low.popFirst() }
        while let item = high.first, item.time <= expiry { high.popFirst() }
        while let item = low.last, item.level >= next.level { low.popLast() }
        while let item = high.last, item.level <= next.level { high.popLast() }
        low.append(next)
        high.append(next)

        let spread = high.first!.level - low.first!.level
        if spread > 4000 {
            notifications.prepend(next.time + spread)
        } else {
            notifications.append(spread)
        }
        if notifications.count >= 96 {
            deliver(limit: 79)
        }
        digest = digest &* 65599 ^ UInt64(spread)
    }

    mutating func deliver(limit: Int) {
        for _ in 0..<limit {
            guard let value = notifications.popFirst() else { break }
            digest = digest &* 33 &+ UInt64(value)
        }
    }
}

func readings(_ count: Int) -> [Reading] {
    var result: [Reading] = []
    var random: UInt32 = 37
    for i in 0..<count {
        random = random &* 1103515245 &+ 12345
        let level = Int(random >> 20)
        result.append(Reading(time: i, level: level))
    }
    return result
}

@inline(never)
func monitor(_ series: [Reading]) -> UInt64 {
    var sum: UInt64 = 0
    for width in [17, 83, 263] {
        var window = Monitor(width: width)
        for sample in series {
            window.observe(sample)
            if sample.time % 1024 == 0 {
                let begin = max(0, sample.time + 1 - width)
                let values = series[begin...sample.time].map { $0.level }
                precondition(window.low.first!.level == values.min()!)
                precondition(window.high.first!.level == values.max()!)
            }
        }
        window.deliver(limit: window.notifications.count)
        precondition(window.notifications.first == nil)
        sum = sum &* 257 ^ window.digest
    }
    return sum
}

let samples = readings(42000)
var start = timespec()
var end = timespec()
clock_gettime(CLOCK_MONOTONIC, &start)
let checksum = monitor(samples)
clock_gettime(CLOCK_MONOTONIC, &end)
let elapsed = (end.tv_sec - start.tv_sec) * 1_000_000_000 + (end.tv_nsec - start.tv_nsec)
print("CHK=\(checksum) NS=\(elapsed)")
