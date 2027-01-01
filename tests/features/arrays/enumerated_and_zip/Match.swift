func seats(_ names: [String], _ rows: [Int]) -> [String] {
    return zip(names, rows).map { name, row in "\(name)@\(row)" }
}

func differences(_ a: [Int], _ b: [Int]) -> [Int] {
    var out: [Int] = []
    for (index, pair) in zip(a, b).enumerated() where pair.0 != pair.1 {
        out.append(index * 100 + pair.1 - pair.0)
    }
    return out
}

func steps(_ values: [Int]) -> [Int] {
    return zip(values, values.dropFirst()).map { $1 - $0 }
}

func evenPlaces(_ names: [String]) -> [String] {
    return numbered(names).enumerated().filter { $0.offset % 2 == 0 }.map { $0.element }
}
