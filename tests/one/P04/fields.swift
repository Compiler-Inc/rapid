struct S1 { var a = 1; let b: String; static var s = 1; var c: Int { 1 }; var d = 1 { didSet {} }; private var i = 1; weak var j: AnyObject?; let k = 5; var l, m: Int; struct N { var z = 1 }; @available(*, unavailable) var un: Int { 1 }; var o: Int { willSet {} } ; func ff() {}; var p = 1 }
class C1 { var a = 1; final var g = 1; unowned let u: C1; init() { fatalError() } }
enum E1 { case a, b(Int); case c(x: Int, y: String); static let z = 1; indirect case d(E1); case e }
indirect enum E2 { case x, y(E2) }
enum E4 { case a, b; var q: Int { 1 } }
struct Em {}
struct Em2 { var a: Em; static var z = 1 }
struct Gn<T> { var t: T }
enum X1 { case a(Void), b(Int), c, d(Em), e, f(Em2), g((), Int), h(Never), i(Gn<Em>), j(()), k(X0), l((Em, Em)), m(X9) }
enum X0 {}
enum X9 { case a }
enum X2<T> { case a, b(T), c(Void), d(Gn<T>) }
