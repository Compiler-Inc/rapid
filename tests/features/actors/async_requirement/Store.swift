protocol Store: Sendable {
    var name: String { get }
    var count: Int { get async }
    func value(for key: String) async -> Int?
    func save(_ value: Int, for key: String) async throws
}

enum StoreError: Error {
    case readOnly(String)
}

actor MemoryStore: Store {
    nonisolated let name: String
    private var values: [String: Int] = [:]

    init(name: String) {
        self.name = name
    }

    var count: Int { values.count }

    func value(for key: String) -> Int? {
        return values[key]
    }

    func save(_ value: Int, for key: String) {
        values[key] = value
    }
}

struct FixedStore: Store {
    let name: String
    let answer: Int

    var count: Int { -1 }

    func value(for key: String) async -> Int? {
        await Task.yield()
        return key.isEmpty ? nil : answer + key.count
    }

    func save(_ value: Int, for key: String) async throws {
        throw StoreError.readOnly(key)
    }
}
