import Foundation
@objc protocol OP26 { func q() }
class K26: NSObject, OP26 { func q() {} }
struct Ob26<T: OP26> { var t: T }
struct Su26<T: K26> { var t: T }
struct An26<T: AnyObject> { weak var t: T?; unowned var u: T }
struct Sm26<A: Sequence, B: Sequence> where A.Element == B.Element { var a: A; var b: B }
struct Co26<T: Hashable & Sendable> { var t: [T: Int] }
func runGenericConstraints() { print(Ob26(t: K26()).t is K26, type(of: Ob26(t: K26())), type(of: Su26(t: K26())), type(of: Sm26(a: [1], b: Set([1]))), Co26(t: ["a": 1])); let k = K26(); print(Mirror(reflecting: An26(t: k, u: k)).children.map { "\($0.label!) \(type(of: $0.value))" }) }
