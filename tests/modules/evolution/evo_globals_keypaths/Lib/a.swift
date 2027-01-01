public let limit = 10
nonisolated(unsafe) public var level = 2
public struct R: Sendable { public var a = 1; public private(set) var b = 2; public var c: Int { a + b }; public init() {}
  public subscript(i: Int) -> Int { get { a + i } set { a = newValue - i } }
  public static let zero = R() }
