func indexSum(_ values: [Int]) -> Int {
    var sum = 0
    for index in values.indices.reversed() { sum = sum * 3 + index }
    return sum
}

func pairs(_ values: [Int]) -> [String] {
    var all: [String] = []
    for (index, value) in values.enumerated().reversed() { all.append("\(index)=\(value)") }
    return all
}

func firstThree(_ values: [Int]) -> [Int] {
    var all: [Int] = []
    for value in values.prefix(3).reversed() { all.append(value) }
    return all
}

func countdown(from start: Int) -> [Int] {
    var all: [Int] = []
    for value in (1 ... start).reversed() { all.append(value) }
    return all
}

func everySecond(_ values: [Int]) -> [Int] {
    return stride(from: values.count - 1, through: 0, by: -2).reversed().map { values[$0] }
}

func joined(_ words: [String]) -> String { return words.reversed().joined(separator: "-") }

func backwards<Items: BidirectionalCollection>(_ items: Items) -> [Items.Element] { return items.reversed() }

func lazily(_ values: [Int]) -> [Int] { return values.lazy.map { $0 * 2 }.filter { $0 > 2 }.reversed() }
