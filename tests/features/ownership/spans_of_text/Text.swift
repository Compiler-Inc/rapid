// A short string lies in the value itself, so a span of it points into the variable or the temporary that holds it.
@available(macOS 26.0, iOS 26.0, *)
func sum(_ bytes: borrowing Span<UInt8>) -> Int {
    var n = 0
    for i in bytes.indices { n += Int(bytes[i]) }
    return n
}

func made(_ n: Int) -> String { "ab\(n)" }

// Writes over memory that somebody gave back too early.
@inline(never)
func others() -> Int {
    var n = 0
    for i in 0..<20 { n += made(i + 90).utf8.count }
    return n
}

@available(macOS 26.0, iOS 26.0, *)
struct Label {
    var name: String
    func total() -> Int {
        let bytes = name.utf8.span
        _ = others()
        return sum(bytes)
    }
}

@available(macOS 26.0, iOS 26.0, *)
func direct(_ s: String) -> Int { sum(s.utf8.span) }

@available(macOS 26.0, iOS 26.0, *)
func kept(_ s: Substring) -> Int {
    let bytes = s.utf8.span
    _ = others()
    return sum(bytes) + sum(bytes)
}

@available(macOS 26.0, iOS 26.0, *)
func ofTemporary() -> [Int] {
    let bytes = made(3).utf8.span
    let text = made(4).utf8Span
    _ = others()
    return [sum(bytes), sum(text.span), text.count]
}

@available(macOS 26.0, iOS 26.0, *)
func each(_ list: [String]) -> Int {
    var n = 0
    for s in list {
        let bytes = s.utf8.span
        n += sum(bytes) + s.utf8Span.count
    }
    return n
}
