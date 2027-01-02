@inline(never)
func require(_ value: Bool) { precondition(value) }

@inline(never)
func ends(_ text: String) -> (Character?, Character?) {
    (text.first, text.last)
}

@inline(never)
func ends(_ part: Substring) -> (Character?, Character?) {
    (part.first, part.last)
}

@inline(never)
func backwards(_ text: String) -> [Character] {
    var result: [Character] = []
    for c in text.reversed() { result.append(c) }
    return result
}

@inline(never)
func backwards(_ part: Substring) -> [Character] {
    var result: [Character] = []
    for c in part.reversed() { result.append(c) }
    return result
}

func checkText(_ text: String) {
    var expected: [Character] = []
    for c in text { expected.append(c) }
    let whole = ends(text)
    require(whole.0 == expected.first)
    require(whole.1 == expected.last)
    require(backwards(text) == Array(expected.reversed()))

    var source = "left\n" + text + "\rright"
    let part = source.dropFirst(5).dropLast(6)
    let edges = ends(part)
    let reversed = backwards(part)
    source.removeAll()
    require(source.isEmpty)
    require(edges.0 == expected.first)
    require(edges.1 == expected.last)
    require(reversed == Array(expected.reversed()))
}

checkText("")
checkText("a")
checkText("\r\n")
checkText("a\0b")
checkText("e\u{301}zé")
checkText("🇮🇳👨‍👩‍👦🇺🇳")
for count in [1, 3, 14, 15, 16, 17, 31, 32, 127] {
    let cluster = "e" + String(repeating: "\u{301}", count: count)
    checkText(cluster)
    checkText(cluster + String(repeating: "q", count: count) + cluster)
    checkText(String(repeating: "a", count: count))
}
