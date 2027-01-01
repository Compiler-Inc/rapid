// A failed decode can leave the first unit of the next scalar buffered.
@inline(never)
func decodeBytes(_ units: [UInt8]) -> [Int] {
    var input = units.makeIterator()
    var decoder = UTF8()
    var values: [Int] = []
    while true {
        switch decoder.decode(&input) {
        case .scalarValue(let value): values.append(Int(value.value))
        case .error: values.append(-1)
        case .emptyInput: return values
        }
    }
}

@inline(never)
func decodeWords(_ units: [UInt16]) -> [Int] {
    var input = units.makeIterator()
    var decoder = UTF16()
    var values: [Int] = []
    while true {
        switch decoder.decode(&input) {
        case .scalarValue(let value): values.append(Int(value.value))
        case .error: values.append(-1)
        case .emptyInput: return values
        }
    }
}

precondition(decodeBytes([]).isEmpty && decodeWords([]).isEmpty)
precondition(decodeBytes([0, 0x41, 0xC2, 0xA2, 0xE2, 0x82, 0xAC, 0xF0, 0x9F, 0x98, 0x80])
             == [0, 65, 0xA2, 0x20AC, 0x1F600])
precondition(decodeBytes([0xED, 0xA0, 0x80, 0xC0, 0x80, 0xE1, 0x80, 0x42, 0xF0, 0x9F])
             == [-1, -1, -1, -1, -1, -1, 66, -1])
precondition(decodeWords([0, 0x41, 0xA2, 0x20AC, 0xD83D, 0xDE00])
             == [0, 65, 0xA2, 0x20AC, 0x1F600])
precondition(decodeWords([0xD800, 0x41, 0xDE00, 0xD800, 0xD83D, 0xDE00, 0xD800])
             == [-1, 65, -1, -1, 0x1F600, -1])
