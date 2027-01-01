// A nil reference or metatype is no AnyObject, and of the metatypes only those of classes are objects.
import Foundation

class C {}
class N: NSObject {}
struct S {}
protocol Q: AnyObject {}
extension C: Q {}

func a1(_ x: Any.Type) -> String { "\(x is AnyObject) \(x is NSObject) \(x is NSObjectProtocol) \(x is NSCopying) \(x is NSError) \(x is C)" }
func a2(_ x: C.Type) -> String { "\(x is AnyObject) \(x is NSObject) \(x is NSObjectProtocol) \(x is NSCopying) \(x is NSError)" }
func a3(_ x: S.Type) -> String { "\(x is AnyObject) \(x is NSObject) \(x is NSObjectProtocol) \(x is NSCopying) \(x is NSError)" }
func a4(_ x: N.Type?) -> String { "\(x is AnyObject) \(x is NSObject) \(x is NSObjectProtocol) \(x is NSCopying) \(x is NSError)" }
func a5<T: AnyObject>(_ x: Any.Type, _: T.Type) -> String { "\(x is T) \(x as? T == nil)" }
func a6<T>(_ x: T.Type) -> String { "\(x is AnyObject) \(x is NSObject)" }
func a7(_ x: Any.Type) -> String { if case let y as AnyObject = x { return "\(y)" }; return "none" }
func a8(_ x: [Any.Type]) -> String { x.map { ($0 as? AnyObject) == nil ? "nil" : "some" }.joined(separator: " ") }
func b1(_ x: C?) -> String { "\(x is AnyObject) \((x as? AnyObject) == nil) \((x as? AnyObject?) == nil)" }
func b2(_ x: NSString?) -> String { "\(x is AnyObject) \((x as? AnyObject) == nil) \(x is NSObjectProtocol)" }
func b3(_ x: (any Q)?) -> String { "\(x is AnyObject) \((x as? AnyObject) == nil)" }
func b4<T: AnyObject>(_ x: T?) -> String { "\(x is AnyObject) \((x as? AnyObject) == nil)" }
func b5(_ x: AnyObject?) -> String { "\(x is AnyObject) \((x as? AnyObject) == nil)" }
func b6(_ x: C.Type?) -> String { "\(x is AnyObject) \((x as? AnyObject) == nil)" }
func b7(_ x: Any.Type?) -> String { "\(x is AnyObject) \((x as? AnyObject) == nil)" }
func b8(_ x: (C & Q)?) -> String { "\(x is AnyObject) \((x as? AnyObject) == nil)" }
/* What a value holds is another matter: these nils become objects. */
func b9(_ x: S?, _ y: C??) -> String { "\(x is AnyObject) \(y is AnyObject) \((x as? AnyObject) is NSNull)" }
func force(_ x: C?, _ y: C.Type, _ z: Any.Type?) -> (AnyObject, AnyObject, AnyObject, NSObjectProtocol) {
    (x as! AnyObject, y as! AnyObject, z as! AnyObject, y as! NSObjectProtocol)
}
