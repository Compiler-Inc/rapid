protocol Pr34 { func t() -> Any.Type }
extension Pr34 { func t() -> Any.Type { type(of: self) } }
class A34: Pr34 { class func make() -> Self { self.init() }; required init() {} ; func dyn() -> Any.Type { type(of: self) } }
class B34: A34 {}
struct S34<T>: Pr34 { var t: T }
func g34<T>(_ t: T) -> (Any.Type, Any.Type) { (T.self, type(of: t)) }
func ge34<T: Pr34>(_ t: T) -> Any.Type { t.t() }
func runTypeOf() { let a: A34 = B34(), p: any Pr34 = S34(t: 1), y: Any = a, e: any Pr34 = B34()
  print(type(of: a), type(of: p), type(of: y), g34(a), g34(p), g34(y), ge34(a), ge34(S34(t: a)), a.dyn(), B34.make().t(), type(of: type(of: a)))
  print(type(of: p) == S34<Int>.self, type(of: a) == A34.self, ObjectIdentifier(type(of: a)) == ObjectIdentifier(B34.self)) }
