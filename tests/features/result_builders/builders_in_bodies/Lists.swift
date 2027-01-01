// Builders of one name in several bodies: each attribute means the one around it.
func joined() -> String {
    @resultBuilder struct Parts<Part> {
        static func buildBlock(_ parts: Part...) -> [Part] { parts }
    }
    func make(@Parts<String> _ parts: () -> [String]) -> String { parts().joined(separator: "+") }
    return make {
        "a"
        "b"
    }
}

func counted() -> String {
    @resultBuilder struct Parts<Part> {
        static func buildBlock(_ parts: Part...) -> Int { parts.count }
    }
    func make(@Parts<String> _ parts: () -> Int) -> String { "\(parts())" }
    return make {
        "a"
        "b"
        "c"
    }
}

func nested() -> [String] {
    @resultBuilder struct Line {
        static func buildBlock(_ parts: Int...) -> String { "outer \(parts)" }
    }
    func make(@Line _ parts: () -> String) -> String { parts() }
    let inner = { () -> String in
        @resultBuilder struct Line {
            static func buildBlock(_ parts: Int...) -> String { "inner \(parts)" }
        }
        func make(@Line _ parts: () -> String) -> String { parts() }
        return make { 1; 2 }
    }
    return [make { 3; 4 }, inner()]
}
