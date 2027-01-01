struct Size {
    var width = 1.0
    var height = 2.0
}

struct Settings {
    var name = "plain"
    var tags: [String] = []
    var size = Size()
    var limits: [String: Int] = [:]
    var parent: Size?
    var area: Double {
        get { size.width * size.height }
        set { size.width = newValue / size.height }
    }

    mutating func reset() { self = Settings() }
}

final class Store<State> {
    private(set) var state: State
    private var log: [String] = []

    init(_ state: State) { self.state = state }

    func update(_ body: (inout State) -> Void) { body(&state) }

    @discardableResult
    func take<R>(_ body: (inout State, Int) throws -> R) rethrows -> R { try body(&state, log.count) }

    var updater: (@escaping (inout State) -> Void) -> Void {
        { change in self.log.append("change"); change(&self.state) }
    }
}

extension Array {
    mutating func each(_ body: (inout Element) -> Void) {
        for i in indices { body(&self[i]) }
    }
}
