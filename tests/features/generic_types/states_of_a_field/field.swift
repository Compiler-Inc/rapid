import Foundation

public struct Fault: Equatable, Sendable {
    public let text: String
    public init(text: String) { self.text = text }
}

public enum Field<Content: Equatable & Sendable>: Equatable, Sendable {
    case empty
    case waiting
    case filled(Content)
    case broken(Fault)

    public var content: Content? {
        if case let .filled(content) = self { return content }
        return nil
    }

    public var fault: Fault? {
        if case let .broken(fault) = self { return fault }
        return nil
    }

    public var isWaiting: Bool {
        if case .waiting = self { return true }
        return false
    }

    public var isShown: Bool {
        content != nil
    }

    public func change<Other: Equatable & Sendable>(_ how: (Content) -> Other) -> Field<Other> {
        switch self {
        case .empty: .empty
        case .waiting: .waiting
        case let .filled(content): .filled(how(content))
        case let .broken(fault): .broken(fault)
        }
    }
}
