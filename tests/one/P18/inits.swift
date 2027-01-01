class K {}
protocol I { associatedtype A; init(_ x: A); init?(maybe: A); init(may: A) throws }
class R<T>: I { required init(_ x: T) {}; required init(maybe: T) {}; required init(may: T) {} }
final class F: I { init(_ x: K) {}; init?(maybe: K) { nil }; init(may: K) throws {} }
struct S: I { init(_ x: Int) {}; init?(maybe: Int) { nil }; init(may: Int) throws {} }
class G<T> { init(_ x: T) {} }
class H: G<Int> { override init(_ x: Int) { super.init(x) } }
