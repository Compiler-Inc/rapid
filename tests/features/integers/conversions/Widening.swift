func signBits(_ value: Int8) -> [UInt64] {
    return [
        UInt64(UInt8(bitPattern: value)),
        UInt64(truncatingIfNeeded: value),
        UInt64(value.magnitude),
    ]
}

func fromDouble(_ value: Double) -> String {
    let exactly = Int(exactly: value).map { "\($0)" } ?? "inexact"
    return "\(Int(value)) \(exactly)"
}

func inBase(_ value: Int, _ radix: Int) -> Int? {
    let text = String(value, radix: radix)
    return Int(text, radix: 16)
}
