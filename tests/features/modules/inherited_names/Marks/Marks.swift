public protocol Tagged: Equatable {}
public protocol Refined: Tagged {}
public protocol LocalChoice: Equatable {}

open class Pair<A, B> {
    public init() {}
    public func score() -> Int { 13 }
}
