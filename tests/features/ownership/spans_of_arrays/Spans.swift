// A span points into the elements: the array has to live as long as the span is used, also one that has no name.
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

final class Shelf {
    var items: [UInt8]
    init(_ n: Int) { items = make(n) }
}

@available(macOS 26.0, iOS 26.0, *)
func usedAtOnce(_ n: Int) -> [Int] {
    let first = total(make(n).span)
    _ = others()
    return [first, total(make(n).span.extracting(0..<30)), make(n).span.count]
}

@available(macOS 26.0, iOS 26.0, *)
func ofConstant(_ a: [UInt8]) -> Int {
    let bytes = a.span
    let part = a.span.extracting(1..<4)
    _ = others()
    return total(bytes) * 100 + total(part)
}

@available(macOS 26.0, iOS 26.0, *)
func changedAfter(_ shelf: Shelf) -> Int {
    let n = total(shelf.items.span)
    shelf.items.append(200)
    return n + shelf.items.count
}
