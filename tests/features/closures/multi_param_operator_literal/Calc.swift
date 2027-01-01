struct Stamp {
    let value: Int
    static func + (lhs: Stamp, rhs: Stamp) -> Stamp {
        Stamp(value: lhs.value + rhs.value)
    }
    static func - (lhs: Stamp, rhs: Stamp) -> Stamp {
        Stamp(value: lhs.value - rhs.value)
    }
}

func batchCount(items: Int, limit: Int) -> Int {
    let roundUp = { num, div in
        return (num + div - 1) / div
    }
    return max(1, roundUp(items, limit))
}
