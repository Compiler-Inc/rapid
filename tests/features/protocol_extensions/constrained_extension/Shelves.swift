struct NumberBin: Bin {
    var title: String
    var items: [Int]
}

struct WordBin: Bin {
    var locked: Bool
    var items: [String]
    var title: String { return locked ? "locked words" : "words" }
}

struct Blank {
    var width: Double
}

struct BlankBin: Bin {
    let title = "blanks"
    var items: [Blank]
}

func audit(_ numbers: NumberBin, _ words: WordBin) -> String {
    return "\(numbers.summary), sum \(numbers.total), low \(numbers.smallest(or: 0)); "
        + "\(words.summary), first \(words.smallest(or: "zz"))"
}
