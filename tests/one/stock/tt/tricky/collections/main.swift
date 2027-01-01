class A: Hashable { static func == (a: A, b: A) -> Bool { a === b }; func hash(into h: inout Hasher) {}; class func make() -> Self { fatalError() }; func more() -> Self { type(of: self).make() } }
class B: A {}
let b = B()
let l: [A] = [b] as [B], d: [String: Any] = ["a": b] as [String: B], s: Set<A> = [b] as Set<B>
let k: [A: Any] = [b: 1] as [B: Int], o: [Any?] = [[1]] as [[Int]], n: [[Any]] = [[1]] as [[Int]]
let q: [AnyHashable: A] = ["a": b] as [String: B]
