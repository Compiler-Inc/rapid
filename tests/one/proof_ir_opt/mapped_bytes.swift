@inline(never)
func expand(_ input: String) -> [UInt16] {
    var counter: UInt16 = 0
    var text = input
    let result = text.utf8.map { byte -> UInt16 in
        counter &+= 1
        if counter == 1 { text = "" }
        return UInt16(byte) &+ counter
    }
    precondition(text.isEmpty)
    return result
}

@inline(never)
func widen(_ view: Substring.UTF8View) -> [Int] {
    view.map { Int($0) - 1 }
}

enum Stop: Error { case done }
@inline(never)
func throwing(_ input: String) -> Int {
    var visits = 0
    do {
        _ = try input.utf8.map { byte -> UInt8 in
            visits += 1
            if byte == 0 { throw Stop.done }
            return byte
        }
    } catch { return -visits }
    return visits
}

for s in ["", "A", "π\0λ", "aé中🌲b", String(repeating: "xyç", count: 43)] {
    var expected: [UInt16] = []
    for byte in s.utf8 { expected.append(UInt16(byte) + UInt16(expected.count + 1)) }
    precondition(expand(s) == expected)
    let bytes = s.utf8
    if bytes.count >= 2 {
        let slice = bytes.dropFirst().dropLast()
        var values: [Int] = []
        for byte in slice { values.append(Int(byte) - 1) }
        precondition(widen(slice) == values)
    }
}
precondition(throwing("é\0abc") == -3)
precondition(throwing("é") == 2)
print("ok")
