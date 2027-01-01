actor Server: Uploading {
    private(set) var seen: [String] = []
    let largest: Int
    init(largest: Int) { self.largest = largest }

    func send(_ batch: Batch) async -> Answer {
        switch batch.content {
        case .days(let days):
            seen.append("days \(days)")
            return days.contains(13) ? .otherUser : .saved
        case .window(_, _, let items):
            seen.append("window \(items.count)")
            return .later
        case .items(let type, let added, _):
            guard added.count <= largest else { return .tooLarge }
            seen.append("\(type) \(added.map(\.name).joined())")
            return type == "z" ? .signedOut : .saved
        }
    }
}

struct Shelf: Library {
    func items(of kind: String, from start: Int, to end: Int) async throws -> [Batch.Item] {
        if kind == "locked" { throw Locked() }
        if kind == "none" { return [] }
        var items: [Batch.Item] = []
        for number in start..<end { items.append(Batch.Item(name: "\(number)", value: Double(number))) }
        return items
    }

    func watch(_ kinds: [String], onCall: @escaping @Sendable (Int) async -> Void) async {
        for (number, _) in kinds.enumerated() { await onCall(number) }
    }
}
