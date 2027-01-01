func numbered(_ words: [String]) -> [String] {
    return words.prefix(5).enumerated().map { index, word in "\(index)" + word }
}

func zipped(_ words: [String]) -> [String] {
    return zip(words, words).enumerated().map { index, both in "\(index)" + both.0 + both.1 }
}

func weighted(_ values: [Int]) -> Int {
    var sum = 0
    for (index, value) in values.dropLast().enumerated() { sum += index * value }
    return sum
}

func size<Items: Collection>(_ items: Items) -> Int { return items.isEmpty ? 0 : items.count }

func head<Items: Collection>(_ items: Items) -> Items.Element? { return items.first }

func elements<Items: Sequence>(_ items: Items) -> [Items.Element] { return items.enumerated().map { $0.element } }

func ordered<Items: Sequence>(_ items: Items) -> [Items.Element] where Items.Element: Comparable { return items.sorted() }

func bounds(_ values: [Int]) -> (Int, Int) {
    let rest = values.dropFirst()
    return (rest.startIndex, rest.endIndex)
}

func flat(_ lists: [[Int]]) -> ([Int], Int) { return (lists.joined().map { $0 }, lists.joined().count) }

func tail(_ values: [Int]) -> (Int?, Bool, Int) {
    return (values.prefix(2).last, values.dropFirst().allSatisfy { $0 > 0 }, values.dropFirst().reduce(0, +))
}

func even(below end: Int) -> [Int] { return (0 ..< end).filter { $0 % 2 == 0 } }
