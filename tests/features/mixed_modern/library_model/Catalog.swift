struct Traits: OptionSet, Sendable {
    let rawValue: UInt16

    static let rare = Traits(rawValue: 1 << 2)
    static let damaged = Traits(rawValue: 1 << 9)
}

struct Volume: Sendable {
    let id: Int
    var title: String
    var price: Double
    var traits: Traits = []
}

enum CatalogError: Error {
    case unknownShelf(String)
}

actor Catalog {
    private let shelves: [String: [Volume]]
    private(set) var requests = 0

    init(shelves: [String: [Volume]]) {
        self.shelves = shelves
    }

    func volumes(on shelf: String) async throws -> [Volume] {
        requests += 1
        await Task.yield()
        guard let volumes = shelves[shelf] else { throw CatalogError.unknownShelf(shelf) }
        return volumes
    }
}
