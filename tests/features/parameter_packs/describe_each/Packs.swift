protocol Describable {
    func describe() -> String
}

struct Crate: Describable {
    var weight: Double
    var label: String

    func describe() -> String {
        return "\(label) \(weight)"
    }
}

struct Pin: Describable {
    var number: Int8

    func describe() -> String {
        return "pin \(number)"
    }
}

func describeAll<each Item: Describable>(_ item: repeat each Item) -> [String] {
    var lines: [String] = []
    repeat lines.append((each item).describe())
    return lines
}

func grouped<each Value>(_ value: repeat each Value) -> (repeat each Value) {
    return (repeat each value)
}

func sizes<each Value>(_ value: repeat each Value) -> [Int] {
    var result: [Int] = []
    repeat result.append(MemoryLayout<each Value>.size)
    return result
}
