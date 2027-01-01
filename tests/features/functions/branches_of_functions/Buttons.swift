@MainActor
final class Pages {
    private(set) var stack = ["home"]
    private(set) var log: [String] = []

    func open(_ page: String) { stack.append(page) }
    func back() {
        log.append("back from \(stack.removeLast())")
    }
    func note() { log.append("note at \(stack.count)") }
}

struct Actions {
    var close: () -> Void
    var ping: @Sendable () -> Void
    var home: @MainActor () -> Void
    var save: (Int) throws -> Int
    var count: (Int) -> Int
}

struct Refused: Error { let at: Int }

@Sendable func shout() { print("shout") }

/// What a button keeps: the plain type of a function.
struct Button {
    let title: String
    let action: () -> Void

    init(_ title: String, action: @escaping () -> Void) {
        self.title = title
        self.action = action
    }

    func press() {
        print("press \(title)")
        action()
    }
}

func now(_ action: () -> Void) { action() }
@MainActor func onMain(_ action: @escaping @MainActor () -> Void) { action() }
