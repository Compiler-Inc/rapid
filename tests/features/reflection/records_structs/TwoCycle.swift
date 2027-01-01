final class N60<T> { var v: T; var peer: N60<T>? = nil; var other: M60<T>? = nil; init(_ v: T) { self.v = v } }
final class M60<T> { var n: N60<T>? = nil; var a: [N60<[T]>] = [] }
func valuesTwoCycle() -> [Any] { [N60(1), M60<String>()] }
func typesTwoCycle() -> [Any.Type] { [N60<Int>.self, M60<Int>.self] }
