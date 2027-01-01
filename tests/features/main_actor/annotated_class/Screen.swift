@MainActor
final class Screen {
    let title: String
    private(set) var rows: [String] = []
    var scale: Double = 1.25
    var selected: Int?

    init(title: String) {
        self.title = title
    }

    func show(_ row: String) -> Int {
        rows.append(row)
        return rows.count
    }

    func select(_ index: Int) {
        selected = rows.indices.contains(index) ? index : nil
    }

    nonisolated func version() -> Int { 208 }
}
