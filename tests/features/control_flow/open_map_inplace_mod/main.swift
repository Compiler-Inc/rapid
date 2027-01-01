// Regression guard: open-addressing probe loop advancing the slot index in place
// modulo capacity (both bitmask and remainder forms) with tombstones.
enum ProbeSlot {
    case empty
    case removed
    case occupied(Int, Int)
}

struct ProbeMap {
    var slots = Array(repeating: ProbeSlot.empty, count: 16)
    var used = 0
    var count = 0

    func locate(_ key: Int, useMod: Bool) -> Int {
        let mask = slots.count - 1
        var index = (key &* 16777619) & mask
        var vacant: Int?
        for _ in slots.indices {
            switch slots[index] {
            case .empty:
                return vacant ?? index
            case .removed:
                if vacant == nil { vacant = index }
            case .occupied(let k, _):
                if k == key { return index }
            }
            index = useMod ? (index + 1) % slots.count : (index + 1) & mask
        }
        preconditionFailure("full table")
    }

    mutating func rebuild(_ useMod: Bool) {
        let old = slots
        let cap = count * 2 > old.count ? old.count * 2 : old.count
        slots = Array(repeating: .empty, count: cap)
        used = 0
        for entry in old {
            if case .occupied(let k, _) = entry {
                slots[locate(k, useMod: useMod)] = entry
                used += 1
            }
        }
    }

    mutating func put(_ key: Int, _ val: Int, useMod: Bool) {
        if (used + 1) * 4 >= slots.count * 3 { rebuild(useMod) }
        let i = locate(key, useMod: useMod)
        let old = slots[i]
        slots[i] = .occupied(key, val)
        switch old {
        case .empty: used += 1; count += 1
        case .removed: count += 1
        case .occupied: break
        }
    }

    mutating func remove(_ key: Int, useMod: Bool) -> Int {
        let i = locate(key, useMod: useMod)
        guard case .occupied(_, let v) = slots[i] else { return -1 }
        slots[i] = .removed
        count -= 1
        return v
    }
}

func check(_ useMod: Bool) -> Int {
    var m = ProbeMap()
    var sum = 0
    for i in 0..<64 { m.put(i, i + 1, useMod: useMod) }
    for i in 0..<64 where i % 3 == 0 { sum = sum &* 31 &+ m.remove(i, useMod: useMod) }
    for i in 0..<64 { m.put((i * 17) % 64, i + 100, useMod: useMod) }
    return sum &+ m.count
}

print("\(check(false)) \(check(true))")
