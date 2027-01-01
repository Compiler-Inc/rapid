func checksum(_ bytes: [UInt8]) -> UInt32 {
    var hash: UInt32 = 2_000_000_011
    for byte in bytes {
        hash ^= UInt32(byte)
        hash = hash &* 16_777_633
        hash = (hash << 5) | (hash >> 27)
    }
    return hash
}

func wrap(_ value: Int8, _ step: Int8) -> [Int8] {
    return [value &+ step, value &- step, value &* step]
}

func overflowing(_ a: Int32, _ b: Int32) -> String {
    let sum = a.addingReportingOverflow(b)
    let product = a.multipliedReportingOverflow(by: b)
    return "\(sum.partialValue) \(sum.overflow) \(product.partialValue) \(product.overflow)"
}
