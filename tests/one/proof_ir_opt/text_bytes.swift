@inline(never)
func bytes(_ s: String, _ source: [UInt8]) -> [UInt8] {
    var a = source
    a += s.utf8
    a.append(contentsOf: s.utf8)
    return a
}

@inline(never)
func portion(_ s: Substring.UTF8View, _ source: [UInt8]) -> [UInt8] {
    var a = source
    a.append(contentsOf: s)
    a += s
    return a
}

@inline(never)
func copy(_ s: String) -> String { s }

@inline(never)
func repeatView(_ s: String, _ n: Int) -> [UInt8] {
    var a = [UInt8]()
    for _ in 0..<n { a += copy(s).utf8 }
    return a
}

@inline(never)
func repeatSlice(_ s: Substring, _ n: Int) -> [UInt8] {
    var a = [UInt8]()
    for _ in 0..<n { a.append(contentsOf: s.utf8) }
    return a
}

let inputs = ["", "a", "a\u{0}b", "e\u{301}", "字💧",
              "012345678901234", "0123456789012345", "A💡bcλñq字e\u{301}zz",
              String(repeating: "az\u{0}β🌗", count: 37)]
var digest = 0
for text in inputs {
    var seed: [UInt8] = [43, 18]
    seed.reserveCapacity(2048)
    var expected = [UInt8]()
    for byte in text.utf8 { expected.append(byte) }
    let actual = bytes(text, seed)
    precondition(seed == [43, 18] && actual == seed + expected + expected)
    precondition(repeatView(text, 3) == expected + expected + expected)
    let slice = text.dropFirst()
    var body = [UInt8]()
    for byte in slice.utf8 { body.append(byte) }
    precondition(repeatSlice(slice, 2) == body + body)
    let v = text.utf8
    for start in 0...min(expected.count, 16) {
        let finish = expected.count - (expected.count - start) / 3
        let lo = v.index(v.startIndex, offsetBy: start)
        let hi = v.index(v.startIndex, offsetBy: finish)
        let tail = Array(expected[start..<finish])
        let part = portion(v[lo..<hi], seed)
        precondition(seed == [43, 18] && part == seed + tail + tail)
        digest += part.count
    }
}
print(digest)
