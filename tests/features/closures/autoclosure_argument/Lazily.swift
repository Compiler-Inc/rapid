func either(_ value: Int?, or fallback: @autoclosure () -> Int) -> Int {
    if let value { return value }
    return fallback()
}

func check(_ condition: @autoclosure () -> Bool, _ message: @autoclosure () -> String, active: Bool) -> String {
    if !active { return "skipped" }
    return condition() ? "ok" : message()
}

final class Deferred {
    private let make: () -> String
    private(set) var reads = 0

    init(_ make: @autoclosure @escaping () -> String) {
        self.make = make
    }

    var value: String {
        reads += 1
        return make() + "#\(reads)"
    }
}
