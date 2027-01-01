@MainActor protocol Listener: AnyObject { func heard(_ text: String) }

final class Button {
    var onTap: (() -> Void)?
    var onChange: ((Int, String) -> Bool)?
    var done: () -> Void = {}
    var convert: @Sendable (Int) -> String = { "\($0)" }
    var throwing: (() throws -> Int)?
    weak var other: Button?
    func tap() { onTap?(); done() }
    func change(_ n: Int) -> Bool { onChange?(n, "c") ?? false }
}

@MainActor final class Screen {
    weak var listener: (any Listener)?
    var update: (@MainActor (Int) -> Void)?
    var steps: [() -> Int] = []
    var named: [String: (Int) -> Int] = [:]
    func say(_ text: String) { listener?.heard(text); update?(text.count) }
}

struct Style {
    var paint: ((Int) -> Int)?
    var name: (Int) -> String
}
