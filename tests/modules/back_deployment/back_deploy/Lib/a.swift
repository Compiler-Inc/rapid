public struct T { public var v: Int; public init(v: Int) { self.v = v }
  @available(macOS 12, *) @backDeployed(before: macOS 27.1) public func newer() -> Int { v + 1 }
  @available(macOS 12, *) @backDeployed(before: macOS 27.1) public var twice: Int { v * 2 } }
@available(macOS 12, *) @backDeployed(before: macOS 99.0) public func future(_ a: Int) throws -> String { "f\(a)" }
