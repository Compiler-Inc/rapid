public protocol Handler: AnyObject {}

public protocol Removable: Handler {
    func tag() -> String
}

public protocol Decoder: ~Copyable {
    associatedtype Out
}

public final class Box<D: Decoder & ~Copyable>: Handler {
    public let decoder: D
    public init(_ decoder: consuming D) {
        self.decoder = decoder
    }
}

extension Box: Removable where D: Equatable {
    public func tag() -> String { "removable" }
}
