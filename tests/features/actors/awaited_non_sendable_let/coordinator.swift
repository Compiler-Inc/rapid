#if swift(>=6)
protocol Transport: Sendable {
    func send(code: Int) async throws -> String
    func fetch(name: String) async throws -> Int
}

final class LiveTransport: Transport {
    let prefix: String
    init(prefix: String) { self.prefix = prefix }
    func send(code: Int) async throws -> String { "\(prefix):\(code)" }
    func fetch(name: String) async throws -> Int { name.count + prefix.count }
}

final class Box: Sendable {
    let tag: String
    init(tag: String) { self.tag = tag }
    func label() async -> String { "box-\(tag)" }
}
#else
protocol Transport {
    func send(code: Int) async throws -> String
    func fetch(name: String) async throws -> Int
}

final class LiveTransport: Transport {
    let prefix: String
    init(prefix: String) { self.prefix = prefix }
    func send(code: Int) async throws -> String { "\(prefix):\(code)" }
    func fetch(name: String) async throws -> Int { name.count + prefix.count }
}

final class Box {
    let tag: String
    init(tag: String) { self.tag = tag }
    func label() async -> String { "box-\(tag)" }
}
#endif

struct Wrapper {
    let box: Box
    func describe() async -> String { "wrap-\(box.tag)" }
}

enum Choice {
    case one(Box)
    func describe() async -> String {
        switch self {
        case let .one(box): return "choice-\(box.tag)"
        }
    }
}

actor Coordinator {
    let transport: Transport
    let backup: Transport?
    let wrapper: Wrapper
    let choice: Choice
    #if swift(>=6)
    let handler: @Sendable (Int) async -> Int
    init(
        transport: Transport,
        backup: Transport?,
        wrapper: Wrapper,
        choice: Choice,
        handler: @escaping @Sendable (Int) async -> Int
    ) {
        self.transport = transport
        self.backup = backup
        self.wrapper = wrapper
        self.choice = choice
        self.handler = handler
    }
    #else
    let handler: (Int) async -> Int
    init(
        transport: Transport,
        backup: Transport?,
        wrapper: Wrapper,
        choice: Choice,
        handler: @escaping (Int) async -> Int
    ) {
        self.transport = transport
        self.backup = backup
        self.wrapper = wrapper
        self.choice = choice
        self.handler = handler
    }
    #endif

    func runInside() async throws -> String {
        let sent = try await transport.send(code: 7)
        let fetched = try await transport.fetch(name: "ok")
        let alt = try await backup?.send(code: 2) ?? "none"
        let w = await wrapper.describe()
        let c = await choice.describe()
        let h = await handler(fetched)
        return "\(sent) \(fetched) \(alt) \(w) \(c) \(h)"
    }
}

#if !swift(>=6)
func runOutside(_ coord: Coordinator) async throws -> String {
    let sent = try await coord.transport.send(code: 9)
    let fetched = try await coord.transport.fetch(name: "go")
    let alt = try await coord.backup?.send(code: 3) ?? "none"
    let w = await coord.wrapper.describe()
    let c = await coord.choice.describe()
    let h = await coord.handler(fetched)
    return "\(sent) \(fetched) \(alt) \(w) \(c) \(h)"
}
#endif
