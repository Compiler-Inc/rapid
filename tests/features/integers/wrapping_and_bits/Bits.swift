func counts(_ value: UInt16) -> [Int] {
    return [value.nonzeroBitCount, value.leadingZeroBitCount, value.trailingZeroBitCount]
}

func shifts(_ value: Int16) -> [Int16] {
    let left = value << 3
    let right = value >> 3
    let farRight = value >> 20
    let farLeft = value << 16
    let distance = -2
    let backwards = value << distance
    let masked = value &>> 17
    return [left, right, farRight, farLeft, backwards, masked]
}

func fields(_ color: UInt32) -> [UInt8] {
    let red = UInt8((color >> 16) & 0xFF)
    let green = UInt8((color >> 8) & 0xFF)
    let blue = UInt8(color & 0xFF)
    return [red, green, blue, ~red]
}

func swapped(_ value: UInt32) -> UInt32 {
    return value.byteSwapped
}
