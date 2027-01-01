struct Handlers {
    var onTap: @MainActor () -> Void
    var onText: (@MainActor (String) -> Int)?
    var plain: () -> Void = {}
    var shared: @Sendable () -> Void = {}
}

func handlerNames() -> [String] {
    ["\(type(of: Handlers(onTap: {}).onTap))", "\((@MainActor () -> Void).self)", "\(Handlers.self)"]
}

func passThrough(_ handler: @escaping @MainActor (Int) -> Int) -> @MainActor (Int) -> Int { handler }

public func publicHandler(_ handler: @MainActor () -> Void, _ other: @Sendable () -> Void) -> Int { 1 }

@MainActor
func runAll() -> Int {
    var total = 0
    let handlers = Handlers(onTap: {}, onText: { $0.count })
    handlers.onTap()
    total += handlers.onText?("four") ?? 0
    total += passThrough { $0 * 2 }(8)
    return total + publicHandler({}, {})
}
