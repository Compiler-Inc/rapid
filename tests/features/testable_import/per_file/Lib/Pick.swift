public func pick(_ x: Any) -> String { "public Any" }
func pick(_ x: Int) -> String { "internal Int" }
func inner(_ x: Any) -> String { "internal Any" }
private func inner(_ x: Int) -> String { "private Int" }

public struct Box {
    public init() {}
    public func get(_ x: Any) -> String { "public get" }
    func get(_ x: Int) -> String { "internal get" }
    private func get(_ x: String) -> String { "private get" }
    fileprivate static var level: Int { 1 }
    static var level2: Int { level + 1 }
}

extension Box {
    public var size: Any { "public size" }
}

struct Item {
    func text() -> String { "Item of Lib" }
}

public enum Space {
    public struct Known { public init() {} }
    struct Item { func text() -> String { "Space.Item of Lib" } }
}

public let everybody = "public let"
let nobody = "internal let"

infix operator <+>: AdditionPrecedence
public func <+> (a: Any, b: Any) -> String { "public <+>" }
func <+> (a: Int, b: Int) -> String { "internal <+>" }

public func inLib() -> String { pick(1) + ", " + Box().get(1) + ", " + inner(1) + ", " + Item().text() }
