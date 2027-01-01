func exact(_ value: Int) -> String {
    var result = ""
    if let small = Int8(exactly: value) { result += "i8 \(small) " }
    if let byte = UInt8(exactly: value) { result += "u8 \(byte) " }
    if let word = UInt32(exactly: value) { result += "u32 \(word) " }
    return result + "."
}

func clamped(_ value: Int) -> (Int8, UInt8, Int16, UInt64) {
    return (Int8(clamping: value), UInt8(clamping: value), Int16(clamping: value), UInt64(clamping: value))
}

func truncated(_ value: Int) -> (Int8, UInt8, Int16, UInt32) {
    return (
        Int8(truncatingIfNeeded: value), UInt8(truncatingIfNeeded: value),
        Int16(truncatingIfNeeded: value), UInt32(truncatingIfNeeded: value)
    )
}
