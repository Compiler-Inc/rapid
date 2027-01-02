enum Loadable<Value: Sendable>: Sendable {
    case idle
    case loaded(Value, refreshError: String?)
}

private extension Loadable<[String]> {
    static let privateItems = Loadable.loaded(["alpha", "beta", "gamma"], refreshError: nil)
}

extension Loadable<[String]> {
    static let items = Loadable.loaded(["one", "two"], refreshError: nil)

    static func countPrivate() -> Int {
        if case let .loaded(values, _) = privateItems {
            return values.count
        }
        return -1
    }
}

struct Holder {
    static let tuple = (1, "ok")
    var pair: (Int, String) = tuple
}

extension Int {
    static let doubled = 21 * 2
}
