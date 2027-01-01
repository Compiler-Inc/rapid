public struct Open: Sendable { public var b: String; var extra1 = 1.5; var hidden = 7; var extra2 = [1, 2]; public var a: Int
  public init(a: Int, b: String) { self.a = a; self.b = b }
  public func show() -> String { "v2 \(a) \(b) \(hidden) \(extra2)" }
  public mutating func bump() { a += 1; hidden += 1 }
  public static var count: Int { 4 } }
