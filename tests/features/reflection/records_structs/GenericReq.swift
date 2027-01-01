struct Co49<T: Hashable & Sendable> { var t: [T: Int] }; struct Sm49<A: Sequence, B: Sequence> where A.Element == B.Element { var a: A; var b: B }; struct An49<T: AnyObject> { var u: T }
final class K49 { var a = 1 }
func valuesGenericReq() -> [Any] { [Co49(t: ["a": 1]), Sm49(a: [1], b: [2]), An49(u: K49())] }
func typesGenericReq() -> [Any.Type] { [Co49<Int>.self, Sm49<[Int], Set<Int>>.self, An49<K49>.self] }
