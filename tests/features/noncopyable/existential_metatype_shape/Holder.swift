public struct Ticket: ~Copyable {
    public let a = 1
    public let b = 2
}

public struct Holder: Sendable {
    private enum _Kind: Sendable {
        case both(_ type: any (~Copyable & ~Escapable).Type)
        case noCopy(_ type: any (~Copyable).Type)
        case noEscape(_ type: any (~Escapable).Type)
        case name(String)
    }

    private var _kind: _Kind

    public init(both type: any (~Copyable & ~Escapable).Type) { self._kind = .both(type) }
    public init(noCopy type: any (~Copyable).Type) { self._kind = .noCopy(type) }
    public init(noEscape type: any (~Escapable).Type) { self._kind = .noEscape(type) }
    public init(name: String) { self._kind = .name(name) }

    public func tag() -> String {
        switch _kind {
        case .both: return "b"
        case .noCopy: return "c"
        case .noEscape: return "e"
        case .name(let s): return "n:\(s)"
        }
    }
}
