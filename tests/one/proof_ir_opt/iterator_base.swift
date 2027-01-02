@inline(never)
func require(_ value: Bool) { precondition(value) }

@inline(never)
func scalarValues(_ text: String) -> [UInt32] {
    var values: [UInt32] = []
    for scalar in text.unicodeScalars { values.append(scalar.value) }
    return values
}

@inline(never)
func backwards(_ view: String.UnicodeScalarView) -> [UInt32] {
    var values: [UInt32] = []
    for scalar in view.reversed() { values.append(scalar.value) }
    return values
}

@inline(never)
func byIndex(_ view: String.UnicodeScalarView) -> [UInt32] {
    var values: [UInt32] = []
    var i = view.endIndex
    while i > view.startIndex {
        i = view.index(before: i)
        values.append(view[i].value)
    }
    return values
}

func checkValues(_ text: String, _ expected: [UInt32]) {
    let view = text.unicodeScalars
    require(scalarValues(text) == expected)
    require(backwards(view) == Array(expected.reversed()))
    require(byIndex(view) == Array(expected.reversed()))
    var i = view.startIndex
    for scalar in expected {
        require(i != view.endIndex)
        require(view[i].value == scalar)
        i = view.index(after: i)
    }
    require(i == view.endIndex)
}

checkValues("", [])
checkValues("\0", [0])
checkValues("a\r\nb", [97, 13, 10, 98])
checkValues("e\u{301}é", [101, 769, 233])
checkValues("\u{7f}\u{80}\u{7ff}\u{800}\u{ffff}\u{10000}\u{10ffff}", [127, 128, 2047, 2048, 65535, 65536, 1114111])
checkValues("x👨‍👩‍👦y", [120, 128104, 8205, 128105, 8205, 128102, 121])
for count in [1, 12, 13, 14, 15, 16, 31, 64, 513] {
    let run = String(repeating: "!", count: count)
    let expected = Array(repeating: UInt32(33), count: count)
    checkValues(run, expected)
    checkValues(run + "π", expected + [960])
}

// A copied iterator keeps its own index and its original collection.
@inline(never)
func checkSnapshots(_ input: String) {
    var text = input
    let expected = scalarValues(text)
    var first = text.unicodeScalars.reversed().makeIterator()
    var second = first
    text += "changed"
    for value in expected.reversed() {
        require(first.next()?.value == value)
    }
    require(first.next() == nil)
    for value in expected.reversed() {
        require(second.next()?.value == value)
    }
    require(second.next() == nil)
    require(text != input)
}

checkSnapshots("")
checkSnapshots("e\u{301}π")
checkSnapshots(String(repeating: "xλ", count: 100))

struct Steps: BidirectionalCollection {
    let storage: [Int]
    var startIndex: Int { 0 }
    var endIndex: Int { storage.count }
    func index(before i: Int) -> Int { i - 1 }
    func index(after i: Int) -> Int { i + 1 }
    subscript(i: Int) -> Int { storage[i] * 3 }
}

@inline(never)
func reverseValues(_ input: Steps) -> [Int] {
    var result: [Int] = []
    for value in input.reversed() { result.append(value) }
    return result
}

require(reverseValues(Steps(storage: [])) == [])
require(reverseValues(Steps(storage: [1, 3, 5])) == [15, 9, 3])
