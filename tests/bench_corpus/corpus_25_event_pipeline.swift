import Darwin

struct Event {
    let tick: Int
    let channel: Int
    var value: Int
}

protocol Stage {
    mutating func process(_ event: Event) -> Event?
    func state() -> UInt64
}

struct Smooth: Stage {
    var prior = [Int](repeating: 0, count: 8)

    mutating func process(_ event: Event) -> Event? {
        let slot = event.channel
        let next = (prior[slot] * 3 + event.value) / 4
        prior[slot] = next
        var filtered = event
        filtered.value = next
        return filtered
    }

    func state() -> UInt64 {
        var value: UInt64 = 0
        for sample in prior { value = value &* 257 ^ UInt64(sample) }
        return value
    }
}

struct Hysteresis: Stage {
    enum Phase {
        case quiet
        case rising(Int)
        case active
        case cooling(Int)
    }

    var phases = [Phase](repeating: .quiet, count: 8)
    var transitions = 0
    var accepted = 0

    mutating func process(_ event: Event) -> Event? {
        let i = event.channel
        let value = event.value
        switch phases[i] {
        case .quiet:
            if value >= 530 { phases[i] = .rising(event.tick) }
            return nil
        case .rising(let since):
            if value < 500 {
                phases[i] = .quiet
                return nil
            }
            guard event.tick - since >= 16 else { return nil }
            phases[i] = .active
            transitions += 1
        case .active:
            if value < 455 { phases[i] = .cooling(event.tick) }
        case .cooling(let since):
            if value >= 480 {
                phases[i] = .active
            } else if event.tick - since >= 24 {
                phases[i] = .quiet
                transitions += 1
                return nil
            }
        }
        accepted += 1
        return event
    }

    func state() -> UInt64 {
        UInt64(transitions) << 32 | UInt64(accepted)
    }
}

struct Throttle: Stage {
    let gap: Int
    var last = [Int](repeating: -1000, count: 8)
    var dropped = 0

    mutating func process(_ event: Event) -> Event? {
        if event.tick - last[event.channel] < gap {
            dropped += 1
            return nil
        }
        last[event.channel] = event.tick
        return event
    }

    func state() -> UInt64 { UInt64(dropped) }
}

func combine(_ result: UInt64, _ event: Event) -> UInt64 {
    let packed = event.tick * 8192 + event.channel * 1024 + event.value
    return result &* 65599 ^ UInt64(packed)
}

// Exercise the same stateful filters via generic requirements and through
// mutable existential storage. The output stream and final states must agree.
@inline(never)
func genericChain<A: Stage, B: Stage, C: Stage>(
    _ events: [Event], _ first: A, _ second: B, _ third: C
) -> UInt64 {
    var a = first
    var b = second
    var c = third
    var digest: UInt64 = 3
    for event in events {
        guard let x = a.process(event), let y = b.process(x), let z = c.process(y) else {
            continue
        }
        digest = combine(digest, z)
    }
    digest = digest &* 31 ^ a.state()
    digest = digest &* 31 ^ b.state()
    return digest &* 31 ^ c.state()
}

@inline(never)
func pipeline(_ events: [Event], stages: [any Stage]) -> UInt64 {
    var filters = stages
    var digest: UInt64 = 3
    for input in events {
        var current: Event? = input
        for i in filters.indices {
            guard let event = current else { break }
            current = filters[i].process(event)
        }
        if let delivered = current { digest = combine(digest, delivered) }
    }
    for stage in filters { digest = digest &* 31 ^ stage.state() }
    return digest
}

func readings(_ count: Int) -> [Event] {
    var result: [Event] = []
    var seed: UInt32 = 131
    for tick in 0..<count {
        seed = seed &* 1664525 &+ 1013904223
        let value = Int(seed >> 22)
        result.append(Event(tick: tick, channel: tick % 8, value: value))
    }
    return result
}

@inline(never)
func process(_ events: [Event]) -> UInt64 {
    let gate = Throttle(gap: 29)
    let a = genericChain(events, Smooth(), Hysteresis(), gate)
    let b = genericChain(events, gate, Smooth(), Hysteresis())
    let first = pipeline(events, stages: [Smooth(), Hysteresis(), gate])
    let second = pipeline(events, stages: [gate, Smooth(), Hysteresis()])
    precondition(a == first && b == second && a != b)
    return first &* 257 ^ second
}

let stream = readings(56000)
var start = timespec()
var end = timespec()
clock_gettime(CLOCK_MONOTONIC, &start)
let checksum = process(stream)
clock_gettime(CLOCK_MONOTONIC, &end)
let elapsed = (end.tv_sec - start.tv_sec) * 1_000_000_000 + (end.tv_nsec - start.tv_nsec)
print("CHK=\(checksum) NS=\(elapsed)")
