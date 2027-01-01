// Forwarding index operations with no contiguous-storage guarantee.
struct Units: Collection {
    let bytes: [UInt8]
    var startIndex: Int { 0 }
    var endIndex: Int { bytes.count }
    func index(after i: Int) -> Int { i + 1 }
    subscript(i: Int) -> UInt8 { bytes[i] }

    func withContiguousStorageIfAvailable<R>(
        _ body: (UnsafeBufferPointer<UInt8>) throws -> R
    ) rethrows -> R? { nil }
}

@inline(never)
func materialize<C: Collection>(_ c: C) -> [C.Element] {
    Array(c)
}

@inline(never)
func verify(_ bytes: [UInt8]) {
    let input = Units(bytes: bytes)
    var output = materialize(input)
    precondition(output == bytes)
    precondition(String(decoding: input, as: UTF8.self) == String(decoding: bytes, as: UTF8.self))
    precondition(String(decoding: input, as: Unicode.ASCII.self) == String(decoding: bytes, as: Unicode.ASCII.self))
    if !output.isEmpty {
        output[0] ^= 255
        precondition(input[0] == bytes[0] && output[0] != input[0])
    }
}

verify([])
verify([65, 0, 67])
verify([0xC2, 0xA2, 0xF0, 0x90, 0x80, 0x80, 0xE0, 0x82])
verify(Array(repeating: 122, count: 319))

// Sharing the storage type alone says nothing about the sequence of elements.
struct Odds: Collection {
    let values: [Int]
    var startIndex: Int { 1 }
    var endIndex: Int { values.count }
    func index(after i: Int) -> Int { i + 2 }
    subscript(i: Int) -> Int { values[i] }
}
precondition(materialize(Odds(values: [3, 8, 4, 5, 9])) == [8, 5])

var reads = 0
struct Edited: Collection {
    let values: [Int]
    var startIndex: Int { 0 }
    var endIndex: Int { values.count }
    func index(after i: Int) -> Int { i + 1 }
    subscript(i: Int) -> Int {
        reads += 1
        return values[i] + 7
    }
}
precondition(materialize(Edited(values: [8, 1, 2])) == [15, 8, 9])
precondition(reads == 3)

var probes = 0
struct Observed: Collection {
    let values: [UInt8]
    var startIndex: Int { 0 }
    var endIndex: Int { values.count }
    func index(after i: Int) -> Int { i + 1 }
    subscript(i: Int) -> UInt8 { values[i] }
    func withContiguousStorageIfAvailable<R>(
        _ body: (UnsafeBufferPointer<UInt8>) throws -> R
    ) rethrows -> R? {
        probes += 1
        return nil
    }
}
precondition(String(decoding: Observed(values: [67, 65]), as: UTF8.self) == "CA")
precondition(probes > 0)
