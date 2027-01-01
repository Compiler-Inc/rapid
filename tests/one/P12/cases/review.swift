// library
class A { init() {}; class func make() -> A { return make() }; static let kind: Int = 1 }
class B: A { override init() { super.init() }; class func again() -> A { return make() }; static func sort() -> Int { return kind } }
enum E { case one; static func first() -> E { return one } }
struct S {}
func soft(_ a: A?) -> B? { return a as? B }
func softer(_ a: A??) -> B? { return a as? B }
func hard(_ a: A?) -> B { return a as! B }
func asks(_ a: A?) -> Bool { return a is B }
func open<T>(_ a: A?, _ t: T.Type) -> T? { return a as? T }
func bound<T: A>(_ a: A?, _ t: T.Type) -> T? { return a as? T }
func some(_ a: A??) -> B?? { return a as? B? }
func level(_ a: A?) -> B?? { return a as? B? }
func more(_ a: A?) -> B??? { return a as? B?? }
func hardSome(_ a: A??) -> B? { return a as! B? }
func whole(_ a: A??) -> Any? { return a as? Any }
