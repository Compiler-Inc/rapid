import Observation

@MainActor
@Observable
final class LibraryModel {
    enum State {
        case empty
        case loaded(Int)
        case failed(String)
    }

    private(set) var state: State = .empty
    private(set) var volumes: [Volume] = []
    private let catalog: Catalog

    init(catalog: Catalog) {
        self.catalog = catalog
    }

    var rareTitles: [String] {
        volumes.filter { $0.traits.contains(.rare) }.map(\.title)
    }

    func load(_ shelf: String) async {
        do {
            let found = try await catalog.volumes(on: shelf)
            volumes = found.sorted { $0.price < $1.price }
            state = .loaded(found.count)
        } catch {
            state = .failed("\(error)")
        }
    }

    func total(_ path: KeyPath<Volume, Double>) -> Double {
        volumes.reduce(0) { $0 + $1[keyPath: path] }
    }
}

@MainActor
func headline(_ model: LibraryModel) -> String {
    withObservationTracking {
        switch model.state {
        case .empty: return "nothing yet"
        case .loaded(let count): return "\(count) volumes"
        case .failed(let reason): return "failed: \(reason)"
        }
    } onChange: {
        print("headline is stale")
    }
}
