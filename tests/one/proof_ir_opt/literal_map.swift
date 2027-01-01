// One output allocation can hold all the fixed-width results. Each
// transform still chooses its values, order and multiplicity.
@inline(never)
func expand(_ input: [(Int, Int)]) -> [Int] {
    input.flatMap { [$0.1, $0.0, $0.1] }
}
precondition(expand([]).isEmpty)
precondition(expand([(9, 4), (-7, 0)]) == [4, 9, 4, 0, -7, 0])
var pairs: [(Int, Int)] = []
for i in 0..<1023 { pairs.append((i, 0 - i)) }
let result = expand(pairs)
precondition(result.count == pairs.count * 3)
for i in pairs.indices {
    precondition(result[i * 3] == -i && result[i * 3 + 1] == i && result[i * 3 + 2] == -i)
}

struct Pixel {
    var red: UInt8
    var green: UInt8
}

@inline(never)
func packed(_ pixels: [Pixel], _ separator: UInt8) -> [UInt8] {
    pixels.flatMap { [$0.green, separator, $0.red, separator, $0.red] }
}
let row = [Pixel(red: 30, green: 0), Pixel(red: 20, green: 200)]
precondition(packed(row, 255) == [0, 255, 30, 255, 30, 200, 255, 20, 255, 20])

// Variable widths, side effects and owned results use the original closure.
@inline(never)
func variable(_ input: [Int]) -> [Int] {
    var index = 0
    return input.flatMap { x -> [Int] in
        index += 1
        if x < 0 { return [] }
        return [x, index]
    }
}
precondition(variable([4, -3, -2, 9]) == [4, 1, 9, 4])

@inline(never)
func repeatText(_ input: [String]) -> [String] {
    input.flatMap { [$0, $0] }
}
let label = String(repeating: "r", count: 80)
precondition(repeatText([label, "s"]) == [label, label, "s", "s"])
