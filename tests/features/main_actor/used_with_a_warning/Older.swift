import Foundation

@preconcurrency func perform(_ body: @escaping @Sendable () -> Void) { body() }
@preconcurrency func performInTurn(_ body: () -> Void) { body() }

@preconcurrency @MainActor
class Panel {
    var width = 3
    static var made = 0
    init() { Panel.made += 1 }
    func grow() { width += 1 }
}

/// These have their actor from the class above, and only a warning with it.
class Sheet: Panel {
    var title = "sheet"
    func rename(_ to: String) -> String {
        title = to
        return title
    }
}

extension Sheet {
    var text: String { "\(title) \(width)" }
    static func plain() -> Sheet { Sheet() }
}

@MainActor
final class Model {
    var turns = 0
    func turn() { turns += 1 }

    /// Functions from before concurrency run this where they are.
    func start() {
        perform { self.turn() }
        perform { [weak self] in self?.turns += 10 }
        performInTurn { [1, 2].forEach { _ in turn() } }
        perform { [1, 2].forEach { _ in self.turn() } }
    }
}
