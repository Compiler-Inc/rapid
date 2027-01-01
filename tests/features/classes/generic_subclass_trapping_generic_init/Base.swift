public protocol ConfigProtocol {
    associatedtype Item
    var code: Int { get }
}

public protocol ExtraProtocol {
    var tag: String { get }
}

public struct SimpleConfig: ConfigProtocol {
    public typealias Item = Int
    public let code: Int
    public init(code: Int) { self.code = code }
}

public struct SimpleExtra: ExtraProtocol {
    public let tag: String
    public init(tag: String) { self.tag = tag }
}

open class BaseVisitor {
    public let mode: Int
    public let label: String

    public init(mode: Int, config: some ConfigProtocol) {
        self.mode = mode
        self.label = "cfg:\(config.code)"
    }

    public init(mode: Int, label: String) {
        self.mode = mode
        self.label = label
    }

    public init<A: ConfigProtocol, B: ExtraProtocol>(mode: Int, first: A, second: B) {
        self.mode = mode
        self.label = "\(first.code):\(second.tag)"
    }

    public init<A: ConfigProtocol>(mode: Int, item: A.Item, marker: A.Type) {
        self.mode = mode
        self.label = "assoc:\(item)"
    }
}

private class BoundedSub<Configuration: ConfigProtocol>: BaseVisitor {
    let configuration: Configuration
    var count: Int

    init(configuration: Configuration, count: Int, label: String? = nil) {
        self.configuration = configuration
        self.count = count
        if let label {
            super.init(mode: 1, label: label)
        } else {
            super.init(mode: 2, config: configuration)
        }
    }
}

private class PlainSub<T>: BaseVisitor {
    let payload: T

    init(payload: T, label: String) {
        self.payload = payload
        super.init(mode: 3, label: label)
    }
}

private class NonGenericSub: BaseVisitor {}

public func runGenericSubclassTrappingGenericInit() -> String {
    let a = BoundedSub(configuration: SimpleConfig(code: 7), count: 1)
    let b = BoundedSub(configuration: SimpleConfig(code: 8), count: 2, label: "custom")
    let c = PlainSub(payload: "ok", label: "plain")
    let d = NonGenericSub(mode: 4, config: SimpleConfig(code: 9))
    let e = NonGenericSub(mode: 5, first: SimpleConfig(code: 6), second: SimpleExtra(tag: "x"))
    return "\(a.mode),\(a.label),\(a.count) \(b.mode),\(b.label),\(b.count) \(c.mode),\(c.label),\(c.payload) \(d.mode),\(d.label) \(e.mode),\(e.label)"
}
