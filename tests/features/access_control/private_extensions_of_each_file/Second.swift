fileprivate extension Int {
    var mark: Int { self * 2 + 1 }
    static let base = 70
    init(word: String) { self = word.count * 100 }
}

fileprivate extension Array where Element == Int { var total: Int { reduce(1, *) } }

extension Text {
    private static let gap = 1
    private func padded(_ n: Int) -> String { String(repeating: "_", count: n) + s }
    func second() -> String { padded(Self.gap) }
}

func secondSum() -> Int { [2, 3, 4].total + 5.mark + Int.base + Int(word: "ab") }
