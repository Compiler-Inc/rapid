struct Packet {
    let tag: Int
    init(values: [UInt8]) { tag = 10 + values.count }
    init(values: ArraySlice<UInt8>) { tag = 20 + values.count }
}

let parts: [UInt8] = [4, 5, 6]
let tail = parts[1...]
print(Packet(values: [0] + [1, 2]).tag)
print(Packet(values: [0x10] + parts).tag)
print(Packet(values: tail + [7]).tag)

struct Table: ExpressibleByDictionaryLiteral {
    typealias Key = Int
    typealias Value = UInt8
    init(dictionaryLiteral pairs: (Int, UInt8)...) {}
}
func + (lhs: [Int: UInt8], rhs: [Int: UInt8]) -> [Int: UInt8] { lhs }
func + (lhs: Table, rhs: Table) -> Table { lhs }
func choose(_ x: [Int: UInt8]) -> Int { 1 }
func choose(_ x: Table) -> Int { 2 }
print(choose([0: 1] + [2: 3]))
