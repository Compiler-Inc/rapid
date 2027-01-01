// Library operators whose bodies every user compiles: ?? and Optional.map, which match on a value.

public final class Tag {
    public let name: String
    public init(_ name: String) { self.name = name }
}

public func number(_ a: Int?) -> Int { return a ?? 3 }

public func either(_ a: Int?, _ b: Int?) -> Int? { return a ?? b }

public func text(_ a: String?) -> String { return a ?? "none" }

public func tag(_ a: Tag?, _ b: Tag) -> Tag { return a ?? b }

public func called(_ a: Int?, _ other: () -> Int) -> Int { return a ?? other() }
