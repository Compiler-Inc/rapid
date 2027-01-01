struct Text { var s: String }

private extension Int {
    var mark: Int { self * 2 }
    static let base = 7
    init(word: String) { self = word.count }
}

private extension Array where Element == Int { var total: Int { reduce(0, +) } }

private extension Text {
    static let gap = 3
    func padded(_ n: Int) -> String { s + String(repeating: ".", count: n) }
}

extension Text { func first() -> String { padded(Text.gap) } }

func firstSum() -> Int { [1, 2, 3].total + 5.mark + Int.base + Int(word: "abcd") }
