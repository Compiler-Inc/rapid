public struct Open { public var a: Int; public var b: String; var hidden = 7
  public init(a: Int, b: String) { self.a = a; self.b = b }
  public func show() -> String { "\(a) \(b) \(hidden)" }
  public mutating func bump() { a += 1; hidden += 1 }
  nonisolated(unsafe) public static var count = 3 }
@frozen public struct Fixed { public var x: Int32; public var o: Bool
  public init(x: Int32, o: Bool) { self.x = x; self.o = o } }
