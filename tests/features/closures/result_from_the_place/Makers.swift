/// Each function notes which type T became.
func make<T>(_ f: () -> T, _ s: inout String) -> T { s += "\(T.self);"; return f() }
func some<T>(_ f: () -> T, _ s: inout String) -> T? { s += "\(T.self);"; return f() }
func many<T>(_ f: () -> T, _ s: inout String) -> [T] { s += "\(T.self);"; return [f()] }
func pass<A, T>(_ a: A, _ s: inout String, _ f: (A) -> T) -> T { s += "\(T.self);"; return f(a) }
func fails<T>(_ s: inout String, _ f: () throws -> T) rethrows -> T { s += "\(T.self);"; return try f() }
func take<T>(_ t: T) -> String { "\(T.self)" }
func anyOf(_ a: Any) -> String { "\(type(of: a))" }
protocol P {}; class Shape: P {}; class Circle: Shape {}; struct Dot: P {}
struct Box<T> { var v: T; init(_ s: inout String, _ f: () -> T) { s += "\(T.self);"; v = f() } }
func two<T>(_ t: T, _ s: inout String, _ f: () -> T) -> T { s += "\(T.self);"; return f() }
func opt<T>(_ t: T?, _ s: inout String, _ f: () -> T) -> T { s += "\(T.self);"; return f() }
func pair<T>(_ s: inout String, _ f: () -> T, _ g: () -> T) -> T { s += "\(T.self);"; _ = g(); return f() }
func conv<T, U>(_ s: inout String, _ f: () -> T, _ g: (T) -> U) -> U { s += "\(T.self),\(U.self);"; return g(f()) }
func lazyly<T>(_ s: inout String, _ f: @autoclosure () -> T) -> T { s += "\(T.self);"; return f() }
func bound<T: P>(_ s: inout String, _ f: () -> T) -> T { s += "\(T.self);"; return f() }
func hash<T: Hashable>(_ s: inout String, _ f: () -> T) -> T { s += "\(T.self);"; return f() }
func one() -> Int { 1 }
struct Guarded<S> { var v: S; func with<R>(_ s: inout String, _ f: (S) throws -> R) rethrows -> R { s += "\(R.self);"; return try f(v) } }
enum E: Error { case e }
