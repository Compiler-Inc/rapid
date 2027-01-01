struct Chain {
    var log: [String] = []
    func add(_ s: String) -> Chain { Chain(log: log + [s]) }
    func wrap(_ f: (String) -> String) -> Chain { Chain(log: log.map(f)) }
    var twice: Chain { Chain(log: log + log) }
}
func build(_ n: Int) -> Chain {
    Chain()
        .add("start")
        #if os(macOS)
        .add("mac")
        .wrap { "<\($0)>" }
        #elseif os(iOS)
        .add("ios")
        #endif
        .add("n\(n)")
        #if DEBUG
        .add("debug")
        #else
        .twice
        #endif
}
func nested() -> [String] {
    return Chain()
        #if !os(Linux)
        .add("a")
        #if canImport(Foundation)
        .add("f")
        #endif
        #endif
        .log
}
