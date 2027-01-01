protocol P {}
struct X: P {}
struct Y: P {}
struct Box<Element: P>: Hashable {
    let t: Element.Type
    static func == <T, U>(lhs: Box<T>, rhs: Box<U>) -> Bool {
        lhs.t == rhs.t
    }
    func hash(into h: inout Hasher) { h.combine(ObjectIdentifier(t)) }
}
let a = Box(t: X.self)
let b = Box(t: Y.self)
print(a == a, b == b, a.hashValue == a.hashValue)

struct Pair<Outer, Element: P>: Equatable {
    let value: Int
    static func == <T, U>(lhs: Pair<Outer, T>, rhs: Pair<Outer, U>) -> Bool {
        lhs.value == rhs.value
    }
}
func equal<T: Equatable>(_ a: T, _ b: T) -> Bool { a == b }
let p = Pair<String, X>(value: 7)
print(equal(p, p), equal(p, Pair<String, X>(value: 8)))
