@available(macOS 27.0, *) public func fresh() -> Int { 27 }
@available(macOS 27.0, *) open class FreshC { public init() {}; open func f() -> Int { 5 } }
public enum E { case a; @available(macOS 27.0, *) case b }
public func old() -> Int { 1 }
