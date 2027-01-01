protocol Root {
    func name() -> String
}

protocol Loadable: Root, Sendable {
    func load() async throws -> Int
}

protocol Closable: Root {
    var open: Bool { get }
}

protocol Resource: Closable, Root, Loadable {
    func reset() throws
}

protocol Shared: AnyObject {
    associatedtype Content
    var content: Content { get set }
}
