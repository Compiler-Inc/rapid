import Foundation

struct Setup: Codable, Sendable, Equatable {
    let owner: String
    let since: Date
    let kinds: [String]
    let phone: String?
}

struct State: Sendable {
    private let saved: SavedFile

    init(file: URL = State.savedFile) {
        saved = SavedFile(url: file)
    }

    static let savedFile = URL.temporaryDirectory
        .appending(path: "Station", directoryHint: .isDirectory)
        .appending(path: "state.plist", directoryHint: .notDirectory)

    var isReadable: Bool {
        saved.read { _ in true } ?? false
    }

    var setup: Setup? {
        saved.read { $0.setup } ?? nil
    }

    func save(_ setup: Setup) {
        saved.change { $0.setup = setup }
    }

    func mark(for kind: String) -> Data? {
        saved.read { $0.marks[kind] } ?? nil
    }

    func saveMark(_ mark: Data, for kind: String) {
        saved.change { $0.marks[kind] = mark }
    }

    func clearMark(for kind: String) {
        saved.change { $0.marks[kind] = nil }
    }

    var pending: Set<Int> {
        saved.read { $0.pending } ?? []
    }

    func savePending(_ numbers: Set<Int>) {
        saved.change { $0.pending = numbers }
    }

    func clear() {
        saved.clear()
    }
}
