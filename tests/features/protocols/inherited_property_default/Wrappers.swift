struct Capsule<T> {
    let base: T
}

protocol Wrapped {
    associatedtype Item
    var current: String { get }
    static var container: Capsule<Item>.Type { get set }
    var instance: Capsule<Item> { get set }
}

extension Wrapped {
    var current: String { String(describing: Self.self) }
    static var container: Capsule<Self>.Type {
        get { Capsule<Self>.self }
        set { print("static", Self.self) }
    }
    var instance: Capsule<Self> {
        get { Capsule(base: self) }
        set { print("instance", Self.self) }
    }
}

class Base {}
extension Base: Wrapped {}
final class Derived: Base {}
