// A variable holds the span of an array that has no name: the array lives until the block ends.
@available(macOS 26.0, iOS 26.0, *)
func total(_ bytes: borrowing Span<UInt8>) -> Int {
    var n = 0
    for i in bytes.indices { n += Int(bytes[i]) }
    return n
}

func make(_ n: Int) -> [UInt8] { (0..<n).map { UInt8($0) } }

// Takes the memory that somebody gave back too early, and writes over it.
@inline(never)
func others() -> Int {
    var n = 0
    for i in 0..<20 { n += make(i + 90).count }
    return n
}

@available(macOS 26.0, iOS 26.0, *)
func ofTemporary(_ inBlock: Bool) -> Int {
    if inBlock {
        let inner = make(100).span
        _ = others()
        print(total(inner))
    }
    let outer = make(30).span
    _ = others()
    return total(outer)
}

@available(macOS 26.0, iOS 26.0, *)
func partOfTemporary() -> Int {
    let part = make(100).span.extracting(0..<30)
    _ = others()
    return total(part)
}

@available(macOS 26.0, iOS 26.0, *)
func assigned(_ a: [UInt8], _ b: [UInt8]) -> [Int] {
    var bytes = a.span
    let first = total(bytes)
    bytes = b.span
    _ = others()
    return [first, total(bytes)]
}
