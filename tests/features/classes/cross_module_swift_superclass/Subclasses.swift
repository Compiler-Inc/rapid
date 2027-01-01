import BaseKit

public class StepCounter: Counter {
    public var step: Int
    public init(value: Int, step: Int, label: String) {
        self.step = step
        super.init(value: value, label: label)
    }
    public override func describe() -> String {
        "\(super.describe())+\(step)"
    }
}

public class TaggedNode: FixedNode {
    public var extra: Int
    public init(id: Int, extra: Int) {
        self.extra = extra
        super.init(id: id)
    }
    public override func code() -> Int {
        super.code() + extra
    }
}

public class NamedIntBox: GenericBox<Int> {
    public var name: String
    public init(_ item: Int, name: String) {
        self.name = name
        super.init(item)
    }
    public override func tag() -> String {
        "\(super.tag()):\(name):\(item)"
    }
}

public class GenericSubBox<U>: GenericBox<U> {
    public var prefix: String
    public init(_ item: U, prefix: String) {
        self.prefix = prefix
        super.init(item)
    }
    public override func tag() -> String {
        "\(prefix)/\(super.tag())"
    }
}

public func runCrossModule() -> String {
    let sc = StepCounter(value: 5, step: 2, label: "c")
    let tn = TaggedNode(id: 4, extra: 3)
    let nb = NamedIntBox(9, name: "n")
    let gb = GenericSubBox<String>("hi", prefix: "g")
    return "\(callCounter(sc)) \(callFixed(tn)) \(callBox(nb)) \(callBox(gb)) \(gb.item)"
}
