actor Station {
    nonisolated let id = 1
    let tag: String
    private let secret = [1, 2]
    var visits = 0

    init(tag: String) {
        self.tag = tag
        visits = 4
        visits += 1
    }

    static func standard() -> Station { Station(tag: "std") }
    nonisolated func show() -> String { "\(id)\(tag)\(secret.count)" }
    func meets(_ other: Station) -> String { other.tag + tag }
    func visitsOfBoth(_ other: Station) async -> Int { await other.visits * 10 + visits + other.tag.count }
}
