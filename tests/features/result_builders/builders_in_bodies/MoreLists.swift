func reversed() -> String {
    @resultBuilder struct Parts<Part> {
        static func buildBlock(_ parts: Part...) -> [Part] { parts.reversed() }
    }
    func make(@Parts<String> _ parts: () -> [String]) -> String { parts().joined(separator: "-") }
    return make {
        "a"
        "b"
    }
}
