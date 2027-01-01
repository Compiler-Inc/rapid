// The decoder carries a named enum payload across loop backedges.
// Empty input must terminate the loop even after an incomplete sequence.
@inline(never)
func consume(_ input: [[UInt8]]) -> Int {
    func completed(_ result: UnicodeDecodingResult) -> Bool {
        if case .emptyInput = result { return true }
        return false
    }

    var finished = 0
    for chunk in input {
        var it = chunk.makeIterator()
        var state = UTF8()
        while !completed(state.decode(&it)) {}
        if it.next() == nil { finished += 1 }
    }
    return finished
}

let records: [[UInt8]] = [[], [0xc3, 0xaf, 0xff], [1, 2, 3], [0xef, 0x94],
                          [0xf0, 0x9f, 0x94, 0x8d], [0x80, 0x41, 0xe2]]
precondition(consume([]) == 0)
precondition(consume(records) == records.count)
