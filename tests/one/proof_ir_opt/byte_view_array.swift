@inline(never)
func require(_ value: Bool) { precondition(value) }

@inline(never)
func bytes(_ view: String.UTF8View) -> [UInt8] {
    Array(view)
}

@inline(never)
func bytes(_ view: Substring.UTF8View) -> [UInt8] {
    Array(view)
}

@inline(never)
func byElement(_ text: String) -> [UInt8] {
    var result: [UInt8] = []
    for byte in text.utf8 { result.append(byte) }
    return result
}

func check(_ text: String, _ first: Int, _ last: Int) {
    var source = text
    let view = source.utf8
    let expected = byElement(source)
    let lo = view.index(view.startIndex, offsetBy: first)
    let hi = view.index(view.startIndex, offsetBy: last)
    let slice = view[lo..<hi]
    let all = bytes(view)
    var part = bytes(slice)
    source += "changed"
    require(all == expected)
    require(part == Array(expected[first..<last]))
    let before = part
    part.append(255)
    require(bytes(slice) == before)
    require(bytes(view) == expected)
    require(source != text)
}

for text in ["", "x", "\0a\r\nb", "e\u{301}", "x❤️y", "a🎟️👨‍👩‍👦z"] {
    let n = text.utf8.count
    for i in 0...n {
        for j in i...n { check(text, i, j) }
    }
}
for length in [1, 7, 8, 13, 14, 15, 16, 17, 32, 127, 1024] {
    let text = String(repeating: "π", count: length)
    check(text, 0, text.utf8.count)
    check(text, 1, text.utf8.count - 1)
    let letters = String(repeating: "x", count: length)
    check(letters, 0, length)
    check(letters, 1, length)
    let trimmed = ("q" + text + "a").dropFirst().dropLast()
    require(bytes(trimmed.utf8) == byElement(text))
}
require(bytes("é".utf8.dropFirst()) == [169])
require(bytes("👍".utf8.dropLast()) == [240, 159, 145])
