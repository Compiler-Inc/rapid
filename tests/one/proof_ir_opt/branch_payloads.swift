// Only the end tag is observed. Both success and error must advance
// the parser, including when it has buffered part of the next scalar.
@inline(never)
func countResults(_ bytes: [UInt8]) -> Int {
    var input = bytes.makeIterator()
    var parser = UTF8()
    var count = 0
    while true {
        if case .emptyInput = parser.decode(&input) { return count }
        count += 1
    }
}

precondition(countResults([]) == 0)
precondition(countResults([0, 65, 0xC2, 0xA2, 0xF0, 0x9F, 0x98, 0x80]) == 4)
precondition(countResults([0xE1, 0x80, 65, 0xF0, 0x9F]) == 3)
precondition(countResults([0x80, 0xC0, 0x80, 0xED, 0xA0, 0x80]) == 6)
