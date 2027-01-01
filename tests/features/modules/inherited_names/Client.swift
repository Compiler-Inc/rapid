import Marks

class Unrelated<T> {
    typealias Refined = T
}

struct Direct: Refined {
    let value: Int
}

protocol Feature: Tagged {
    associatedtype Tagged
}
struct Concrete: Feature {
    typealias Tagged = Int
    let value: Tagged
}

class Parent {
    typealias Visible = Marks.Tagged
}
class Child: Parent {
    struct Nested: Visible { let value: Int }
}

struct Later {
    let value: Int
}
extension Later: Refined {}

struct Outer {
    typealias Visible = Tagged
    struct Nested: Visible {
        typealias Visible = Int
        let value: Visible
    }
}

typealias FixedLeft<T: Equatable> = Pair<Int, T>
final class Derived: FixedLeft<Bool> {}

protocol LocalChoice {}
struct Payload { let n: Int }
struct Local: LocalChoice {
    let value: Payload
}
struct Qualified: Marks.LocalChoice {
    typealias LocalChoice = Int
    let value: LocalChoice
}

typealias Loose = ~Copyable
typealias OpenBound = ~Escapable
enum Flag: Loose { case off, on }
struct Packet: OpenBound { let flag: Flag }

typealias Code = String
enum Word: Code {
    typealias Code = Int
    case hello, goodbye
}

func run() {
    print(Direct(value: 5) == Direct(value: 5), Direct(value: 1) == Direct(value: 2))
    print(Later(value: 3) == Later(value: 4))
    print(Outer.Nested(value: 2) == Outer.Nested(value: 2))
    print(Derived().score())
    print(Local(value: Payload(n: 7)).value.n, Qualified(value: 3) == Qualified(value: 3))
    print(Packet(flag: .on).flag == .on, Word.hello.rawValue)
    print(Concrete(value: 1) == Concrete(value: 2), Child.Nested(value: 3) == Child.Nested(value: 3))
}
