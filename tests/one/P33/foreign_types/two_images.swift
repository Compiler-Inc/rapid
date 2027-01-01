// The stock half of a test with two images. The other one has metadata of the same C types that we wrote (ours.c), and
// hands it out. There must be one metadata for a type, whichever image asks first: "ours" or "stock" as the argument.
import CoreGraphics
import Foundation

@_silgen_name("our_metadata") func ourMetadata(_ i: Int32) -> UnsafeRawPointer

@inline(never) func hide<T>(_ v: T) -> Any { v }

// A value made with nothing but the metadata at hand.
func copy(of type: Any.Type, from bytes: UnsafeRawPointer) -> Any {
  func opened<T>(_: T.Type) -> Any { bytes.load(as: T.self) as Any }
  return _openExistential(type, do: opened)
}
func holds(_ type: Any.Type, _ v: Any) -> Bool {
  func opened<T>(_: T.Type) -> Bool { (v as? T) != nil }
  return _openExistential(type, do: opened)
}
func optional(_ type: Any.Type) -> Any.Type {
  func opened<T>(_: T.Type) -> Any.Type { T?.self }
  return _openExistential(type, do: opened)
}

var failures = 0
func check(_ ok: Bool, _ what: String) {
  if !ok { failures += 1; print("FAIL \(what)") }
}

func one<T>(_ i: Int32, _ value: T, _ other: Any, _ name: String) {
  let oursFirst = CommandLine.arguments[1] == "ours"
  var ours: Any.Type = Int.self, stock: Any.Type = Int.self
  if oursFirst { ours = unsafeBitCast(ourMetadata(i), to: Any.Type.self) }
  stock = T.self
  if !oursFirst { ours = unsafeBitCast(ourMetadata(i), to: Any.Type.self) }
  check(ours == stock, "\(name): the same type")
  check(ObjectIdentifier(ours) == ObjectIdentifier(stock), "\(name): one metadata")
  check(optional(ours) == T?.self, "\(name): the same type inside another one")
  let made = withUnsafeBytes(of: value) { copy(of: ours, from: $0.baseAddress!) }
  check(made is T, "\(name): a value of ours is one of theirs")
  check(holds(ours, hide(value)), "\(name): a value of theirs is one of ours")
  // a cast to a CF class cannot fail
  if !(T.self is AnyObject.Type) { check(!holds(ours, other) && !(other is T), "\(name): another type is not") }
  print(name, String(reflecting: ours), MemoryLayout<T>.size, Mirror(reflecting: made).children.map { "\($0.label ?? "-")" })
}

@main struct Main {
  static func main() {
    one(0, CGRect(x: 1, y: 2, width: 3, height: 4), CGPoint(x: 1, y: 2), "struct")
    one(1, ComparisonResult.orderedDescending, 1, "enum")
    one(2, NSString.CompareOptions.caseInsensitive, UInt(1), "options")
    one(3, Notification.Name("a"), CGRect.zero, "newtype")
    one(4, CGColorSpaceCreateDeviceRGB(), CGMutablePath(), "CF class")
    one(5, CFStringCreateMutable(nil, 0)!, CGColorSpaceCreateDeviceRGB(), "CF class with a superclass")
    one(6, NSRange(location: 3, length: 4), CGPoint(x: 1, y: 2), "struct with a typedef")
    one(7, Decimal(5), CGRect.zero, "bit fields")
    print(failures == 0 ? "PASS" : "FAIL")
    exit(failures == 0 ? 0 : 1)
  }
}
