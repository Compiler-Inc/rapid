@inline(never)
func shifted(_ source: ArraySlice<Int>, by amount: Int) -> [Int] {
    source.map { $0 &+ amount }
}

@inline(never)
func widen(_ bytes: ArraySlice<UInt8>) -> [Int] {
    bytes.map { Int($0) * 5 }
}

enum Stop: Error { case negative }

@inline(never)
func checked(_ source: ArraySlice<Int>, _ seen: inout [Int]) throws -> [Int] {
    try source.map { value in
        seen.append(value)
        if value < 0 { throw Stop.negative }
        return value
    }
}

let values = [41, 33, 11, -4, 12, 3]
precondition(shifted(values[2..<2], by: 3).isEmpty)
precondition(shifted(values[1..<5][2..<4], by: 9) == [20, 5])
var part = values[3...]
part.append(77)
precondition(part.startIndex == 3)
precondition(shifted(part, by: -2) == [-6, 10, 1, 75])
precondition(values[3] == -4)
let bytes: [UInt8] = [100, 8, 3, 254, 0, 65]
precondition(widen(bytes[2..<5]) == [15, 1270, 0])
var seen = [Int]()
let result = try? checked(values[1...], &seen)
precondition(result == nil && seen == [33, 11, -4])
