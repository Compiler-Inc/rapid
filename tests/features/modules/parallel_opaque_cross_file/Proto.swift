public protocol Producer {
    associatedtype Item
    func produce() -> Item
}

public protocol Renderable {
    var rendered: String { get }
}

public func describeProducer<P: Producer>(_ p: P) -> String where P.Item: Renderable {
    p.produce().rendered
}
