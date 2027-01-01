// The module `Lib` that some of the programs import.
@propertyWrapper public struct Clamped {
  var value: Int
  let top: Int
  public init(wrappedValue: Int) { value = min(wrappedValue, 10); top = 10 }
  public init(wrappedValue: Int, top: Int) { value = min(wrappedValue, top); self.top = top }
  public var wrappedValue: Int { get { value } set { value = min(newValue, top) } }
  public var projectedValue: String { "clamped \(value) of \(top)" }
}
@propertyWrapper public final class Shared<Value> {
  var stored: Value
  public init(wrappedValue: Value) { stored = wrappedValue }
  public var wrappedValue: Value { get { stored } set { print("set"); stored = newValue } }
  public var projectedValue: Shared<Value> { self }
}
public struct Space {
  @propertyWrapper public struct Fixed {
    public init() {}
    public var wrappedValue: Int { 7 }
  }
}
@propertyWrapper public struct Kept<T> {
  public var wrappedValue: T
  public init(wrappedValue: T) { print("kept"); self.wrappedValue = wrappedValue }
}
extension Kept where T: ExpressibleByNilLiteral {
  public init() { print("empty"); self.wrappedValue = nil }
}
public protocol Named { var name: String { get } }
@resultBuilder public enum Lines {
  public static func buildExpression(_ s: String) -> String { "<" + s + ">" }
  public static func buildBlock(_ parts: String...) -> String { parts.joined(separator: ",") }
  public static func buildOptional(_ s: String?) -> String { s ?? "none" }
  public static func buildEither(first: String) -> String { "1" + first }
  public static func buildEither(second: String) -> String { "2" + second }
}
public enum Plan { case free, paid }
public enum Grade: Int { case low = 3, high }
public actor Desk { public init() {} }
