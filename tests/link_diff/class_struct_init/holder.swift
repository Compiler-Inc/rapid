public struct Name { public var text: String; public var n: Int }
public struct Outer { public var name: Name }

public final class Holder {
    public var name: Name
    public var outer: Outer
    public init(name: Name, outer: Outer) {
        self.name = name
        self.outer = outer
    }
}
