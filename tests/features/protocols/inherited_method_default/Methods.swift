struct Stamp<Owner> {
    let owner: Owner
}

protocol Stamped {
    associatedtype Owner
    func attach<Value>(_ value: Value) -> (Stamp<Owner>, Value)
    subscript(index: Int) -> Stamp<Owner> { get }
    func kind() -> String
}

extension Stamped {
    func attach<Value>(_ value: Value) -> (Stamp<Self>, Value) {
        (Stamp(owner: self), value)
    }

    subscript(index: Int) -> Stamp<Self> { Stamp(owner: self) }
    func kind() -> String { String(describing: Self.self) }
}

class Counter<Item> {}
extension Counter: Stamped {}
final class Meter: Counter<Int> {}
