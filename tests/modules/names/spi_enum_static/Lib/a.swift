public enum E { case a; @_spi(A) public static var b: Int { 1 }; public static var c: Int { 2 } }
public struct Q { public static func m(_ a: Any) -> String { "public" }; @_spi(A) public static func m(_ a: Int) -> String { "spi" }
  public init(_ a: Any) { print("public init") }; @_spi(A) public init(_ a: Int) { print("spi init") }
  public subscript(a: Any) -> String { "public sub" }; @_spi(A) public subscript(a: Int) -> String { "spi sub" } }
