extension Collection where Element == Int {
    var average: Double {
        if isEmpty {
            return 0
        }
        var total = 0
        for value in self {
            total += value
        }
        return Double(total) / Double(count)
    }
}

extension Sequence {
    func everyOther() -> [Element] {
        var result: [Element] = []
        var keep = true
        for value in self {
            if keep {
                result.append(value)
            }
            keep.toggle()
        }
        return result
    }
}

extension Array where Element: Equatable {
    mutating func removeRepeats() -> Int {
        var kept: [Element] = []
        for value in self where kept.last != value {
            kept.append(value)
        }
        let removed = count - kept.count
        self = kept
        return removed
    }
}
