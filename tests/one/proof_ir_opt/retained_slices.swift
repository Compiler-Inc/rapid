@inline(never)
func separate<C: Collection>(_ bytes: inout C, limit: Int) -> [C] where C.SubSequence == C {
    var pieces = [C]()
    while !bytes.isEmpty && pieces.count < limit {
        let cut = bytes.index(after: bytes.startIndex)
        let piece = bytes.prefix(upTo: cut)
        bytes = bytes.suffix(from: cut)
        pieces.append(piece)
    }
    return pieces
}

@inline(never)
func checkRanges(_ text: String) {
    let expected = Array(text.utf8)
    var view = text.utf8[...]
    let pieces = separate(&view, limit: 9)
    precondition(pieces.count == min(9, expected.count))
    precondition(Array(view) == Array(expected.dropFirst(9)))
    let tail = separate(&view, limit: 1000)
    precondition(view.isEmpty)
    var index = 0
    for piece in pieces + tail {
        precondition(piece.count == 1 && piece.first == expected[index])
        index += 1
    }
    precondition(index == expected.count)
}

checkRanges("")
checkRanges("Å🌿")
checkRanges("a\u{301}bc0123456789012345")
checkRanges(String(repeating: "🌿\0", count: 25))
