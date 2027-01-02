@inline(never)
func fill(_ values: inout [Int], from first: Int, count: Int) {
    values += repeatElement(first, count: count)
    values.append(contentsOf: stride(from: first, to: first + count, by: 1))
}

@inline(never)
func pad(_ bytes: inout [UInt8], count: Int) {
    bytes.append(contentsOf: repeatElement(0xa7, count: count))
}

for n in 0...31 {
    for start in [Int.min, 17, Int.max - n] {
        var values = [-7, 9, -8]
        let saved = values
        fill(&values, from: start, count: n)
        precondition(saved == [-7, 9, -8])
        precondition(values.count == 3 + 2 * n && values[2] == -8)
        for i in 0..<n {
            precondition(values[3 + i] == start)
            precondition(values[3 + n + i] == start + i)
        }
    }
    var bytes: [UInt8] = [0]
    pad(&bytes, count: n)
    precondition(bytes.count == n + 1 && bytes[0] == 0)
    for i in 0..<n { precondition(bytes[1 + i] == 0xa7) }
}
print("ok")
