// The initialized prefix must refer to the destination. The iterator
// must refer to the source and resume at exactly the first unwritten item.
@inline(never)
func copyWords(_ input: [Int], _ extra: Int) {
    let bytes = input.count * MemoryLayout<Int>.stride
    let buffer = UnsafeMutableRawBufferPointer.allocate(byteCount: bytes + extra, alignment: 16)
    defer { buffer.deallocate() }
    for i in 0..<buffer.count { buffer[i] = 0xAB }
    var (rest, used) = buffer.initializeMemory(as: Int.self, from: input)
    precondition(used.count == input.count)
    precondition(UnsafeMutableRawPointer(used.baseAddress!) == buffer.baseAddress!)
    for i in input.indices { precondition(used[i] == input[i]) }
    for i in bytes..<buffer.count { precondition(buffer[i] == 0xAB) }
    precondition(rest.next() == nil)
    precondition(rest.next() == nil)
}

copyWords([], 3)
copyWords([Int.min, 7, Int.max, -3], 0)
copyWords(Array(0..<307), 11)

let empty = UnsafeMutableRawBufferPointer(start: nil, count: 0)
var (tail, none) = empty.initializeMemory(as: Int.self, from: [Int]())
precondition(none.count == 0 && none.baseAddress == nil)
precondition(tail.next() == nil)

@inline(never)
func copyBytes(_ input: [UInt8]) {
    let buffer = UnsafeMutableRawBufferPointer.allocate(byteCount: input.count, alignment: 1)
    defer { buffer.deallocate() }
    var (rest, used) = buffer.initializeMemory(as: UInt8.self, from: input)
    precondition(used.count == input.count && rest.next() == nil)
    for i in input.indices { precondition(buffer[i] == input[i]) }
}
copyBytes([0, 1, 128, 255, 200, 100, 7])

// A general sequence can exceed capacity and have observable iteration.
struct Steps: Sequence, IteratorProtocol {
    var i = 0
    mutating func next() -> Int? {
        i += 2
        return i
    }
}
let raw = UnsafeMutableRawBufferPointer.allocate(byteCount: 3 * MemoryLayout<Int>.stride, alignment: 16)
var (rest, used) = raw.initializeMemory(as: Int.self, from: Steps())
precondition(used.count == 3 && used[2] == 6)
precondition(rest.next() == 8)
raw.deallocate()

// Nontrivial values need individual ownership transfers.
@inline(never)
func copiedText(_ input: [String]) -> String {
    let size = input.count * MemoryLayout<String>.stride
    let bytes = UnsafeMutableRawBufferPointer.allocate(byteCount: size, alignment: 16)
    let result = bytes.initializeMemory(as: String.self, from: input)
    let text = result.initialized[1]
    result.initialized.deinitialize()
    bytes.deallocate()
    return text
}
precondition(copiedText(["", String(repeating: "z", count: 87)]) == String(repeating: "z", count: 87))
