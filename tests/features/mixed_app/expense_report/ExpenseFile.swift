import Foundation

enum ExpenseFileError: LocalizedError, Equatable {
    case missing(String)
    case tooLarge(cents: Int)

    var errorDescription: String? {
        switch self {
        case .missing(let name): return "No file \(name)"
        case .tooLarge(let cents): return "Expense of \(cents) is too large"
        }
    }
}

protocol ExpenseStorage: AnyObject {
    func read(_ name: String) throws -> Data
    func write(_ data: Data, to name: String) throws
}

final class MemoryStorage: ExpenseStorage {
    private var files: [String: Data] = [:]

    func read(_ name: String) throws -> Data {
        guard let data = files[name] else { throw ExpenseFileError.missing(name) }
        return data
    }

    func write(_ data: Data, to name: String) throws {
        files[name] = data
    }
}

struct ExpenseFile {
    let storage: any ExpenseStorage
    let name: String

    func load() throws -> [Expense] {
        return try JSONDecoder().decode([Expense].self, from: storage.read(name))
    }

    func append(_ expense: Expense) throws {
        guard expense.cents < 1_000_000 else { throw ExpenseFileError.tooLarge(cents: expense.cents) }
        var all = (try? load()) ?? []
        all.append(expense)
        let encoder = JSONEncoder()
        encoder.outputFormatting = [.sortedKeys]
        try storage.write(encoder.encode(all), to: name)
    }
}
