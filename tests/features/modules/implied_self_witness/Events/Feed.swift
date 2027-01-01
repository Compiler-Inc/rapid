public protocol Feed: AnyObject {
    func attach<S: Sink>(_ sink: S) where S.Owner == Self
}
public protocol Sink {
    associatedtype Owner: Feed
    func accept(_ owner: Owner)
}

public struct Handler<Owner: Feed>: Sink {
    let run: (Owner) -> Void
    public init(_ run: @escaping (Owner) -> Void) { self.run = run }
    public func accept(_ owner: Owner) { run(owner) }
}

public extension Feed {
    func observe(_ run: @escaping (Self) -> Void) {
        attach(Handler(run))
    }
}
