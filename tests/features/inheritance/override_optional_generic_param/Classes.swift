open class A<T> { public init() {}; open func f(_ x: T, _ n: Int) -> String { "A \(x) \(n)" }; open func g(_ x: [T], _ t: (T, Int)) -> String { "A \(x) \(t)" } }
open class B<U>: A<U> { open override func f(_ x: U?, _ n: Int?) -> String { "B \(x!) \(n!)" }; open override func g(_ x: [U]?, _ t: (U, Int)?) -> String { "B \(x!) \(t!.0) \(t!.1)" } }
open class C: B<String> { open override func f(_ x: String?, _ n: Int?) -> String { "C \(x ?? "none") \(n ?? 9)" }; open override func g(_ x: [String]?, _ t: (String, Int)?) -> String { "C \(x!) \(t!.0) \(t!.1)" } }
public func use(_ a: A<String>) { print(a.f("one", 1), a.g(["x"], ("y", 2))) }
public func use2<T>(_ a: A<T>, _ t: T) { print(a.f(t, 1), a.g([t], (t, 2))) }
