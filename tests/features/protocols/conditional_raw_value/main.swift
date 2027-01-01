indirect enum Outcome<A, B> {
    case left(A)
    case right(B)
}

extension Outcome: RawRepresentable where A: RawRepresentable, B: RawRepresentable, A.RawValue == B.RawValue {
    typealias RawValue = A.RawValue

    init?(rawValue: RawValue) {
        if let item = A(rawValue: rawValue) { self = .left(item) }
        else if let item = B(rawValue: rawValue) { self = .right(item) }
        else { return nil }
    }

    var rawValue: RawValue {
        switch self {
        case let .left(item): return item.rawValue
        case let .right(item): return item.rawValue
        }
    }
}

extension Outcome: Equatable where A: Equatable, B: Equatable {}
extension Outcome: Hashable where A: Hashable, B: Hashable {}

enum State: Int { case ready = 3 }
typealias Either = Outcome<State, State>
let a = Either.left(.ready)
let b = Either.right(.ready)
print(a == b, a.rawValue == b.rawValue)
print(Set([a, b, a]).count)
let plain = Outcome<Int, Int>.left(3)
print(plain == .left(3), plain == .right(3))
