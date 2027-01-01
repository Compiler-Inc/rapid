// A pattern takes off the levels that its type does not have, whatever the type is, and casts the rest as it is.
import Foundation
class Base { var n = 1 }
final class Derived: Base { var m = 2 }
func parameter<T>(_ x: Int?, _: T.Type) -> String {
    switch x {
    case let y as T: return "is \(y)"
    default: return "other"
    }
}
func tested<T>(_ x: Int??, _: T.Type) -> Bool { if case is T = x { return true }; return false }
func classes(_ x: Base?) -> String {
    switch x {
    case let d as Derived: return "derived \(d.m)"
    case let b?: return "base \(b.n)"
    case nil: return "nil"
    }
}
func isDerived(_ x: Base??) -> Bool { if case is Derived = x { true } else { false } }
func levels(_ x: Any?) -> String {
    switch x {
    case let i as Int: "int \(i)"
    case let s as String?: "string \(String(reflecting: s))"
    case is Double: "double"
    default: "other"
    }
}
func equatable(_ x: Int?) -> String { if case let y as any Equatable = x { "\(y)" } else { "none" } }
func object(_ x: Base?) -> Bool { if case is AnyObject = x { true } else { false } }
func bridged(_ x: Any?) -> String {
    switch x {
    case let s as NSString: "ns \(s.length)"
    case let n as NSNumber: "number \(n.intValue)"
    default: "neither"
    }
}
func fromObject(_ x: NSString?) -> String { if case let s as String = x { "text " + s } else { "none" } }
func toObject(_ x: String?) -> Int { if case let s as NSString = x { s.length } else { -1 } }
