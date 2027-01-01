func reports() -> [Report] {
    [Report(title: "a"), Report(title: "b", summary: "given"), Report(title: "c", summary: nil, pages: 9)]
}

func series() -> [Int] {
    var made = Series(first: 1), given = Series(first: 1, all: [4, 5, 6], count: { 8 })
    return made.all + [made.count()] + given.all + [given.count()]
}

func plain() -> [String?] {
    var a = Plain(), b = Plain(word: .some(nil)), c = Plain(word: "x")
    return [a.word, b.word, c.word]
}
