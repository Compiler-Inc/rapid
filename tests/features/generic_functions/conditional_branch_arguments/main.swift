protocol Component { var number: Int { get } }
struct N: Component { let number: Int }
enum Side<A: Component, B: Component>: Component {
    case a(A)
    case b(B)
    var number: Int {
        switch self {
        case .a(let x): return x.number
        case .b(let x): return x.number
        }
    }
}
struct Choice {
    static func make<A, B>(first: A) -> Side<A, B> { .a(first) }
    static func make<A, B>(second: B) -> Side<A, B> { .b(second) }
}
extension Component {
    func apply<Other: Component>(_ yes: Bool, change: (Self) -> Other) -> some Component {
        yes ? Choice.make(first: change(self)) : Choice.make(second: self)
    }
}
print(N(number: 1).apply(true) { N(number: $0.number + 2) }.number)
print(N(number: 1).apply(false) { N(number: $0.number + 2) }.number)
