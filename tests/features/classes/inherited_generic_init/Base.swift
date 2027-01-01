public protocol ConfigTag {}

public struct BasicTag: ConfigTag {
    public init() {}
}

open class BaseNode {
    public let value: Int

    public init(value: Int, config: some ConfigTag) {
        self.value = value
    }

    public init(value: Int) {
        self.value = value
    }
}

private class CustomNode: BaseNode {
    let extra: Int

    init(extra: Int) {
        self.extra = extra
        super.init(value: extra * 2)
    }
}

private class InheritingNode: BaseNode {}

public func runInheritedGenericInit() -> String {
    let a = CustomNode(extra: 7)
    let b = InheritingNode(value: 3, config: BasicTag())
    let c = InheritingNode(value: 9)
    return "\(a.value),\(a.extra) \(b.value) \(c.value)"
}
