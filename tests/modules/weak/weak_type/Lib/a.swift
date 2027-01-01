@available(macOS 28.0, *) public struct Ghost { public var a = 1; public init() {}; public func f() -> Int { a } }
public struct Old { public init() {}; @available(macOS 28.0, *) public func late() -> Int { 3 } }
public func old() -> Int { 1 }
