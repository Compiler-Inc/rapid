public struct Name { public var text: String; public var size: Int { text.count } }
public struct Box<T> { public var t: T; public var all: [T] { [t, t] } }
public final class Owner { public var name: Name; public init(_ name: Name) { self.name = name } }
func call<A, B>(_ f: (A) -> B, _ a: A) -> B { f(a) }
