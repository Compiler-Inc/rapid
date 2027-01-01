enum Tag<T> {
    typealias Unit = UInt16
}

func widths<each T, each U>(_ first: repeat each T, other: repeat each U) -> (Int, Int) {
    let left = MemoryLayout<(repeat Tag<each T>.Unit)>.size
    let right = MemoryLayout<(repeat Tag<each U>.Unit)>.size
    return (left, right)
}

print(widths(other: "a"))
print(widths(false, 1, other: 2, true, "b"))
