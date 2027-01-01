@available(macOS 27.0, *) public func fresh() -> Int { 27 }
@available(macOS 27.0, *) public struct Fresh { public var a = 1; public init() {} ; public func f() -> Int { a } }
@available(macOS 27.0, *) public final class FreshC { public init() {}; public func f() -> Int { 5 } }
public func old() -> Int { 1 }
public struct Old { public init() {}; @available(macOS 27.0, *) public func late() -> Int { 3 } }
