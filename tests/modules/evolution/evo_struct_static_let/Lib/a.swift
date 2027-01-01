public struct Open: Sendable { public var a: Int; public var b: String; var hidden = 7
  public init(a: Int, b: String) { self.a = a; self.b = b }
  public func show() -> String { "\(a) \(b) \(hidden)" }
  public mutating func bump() { a += 1; hidden += 1 }
  public static let count = 3 }
