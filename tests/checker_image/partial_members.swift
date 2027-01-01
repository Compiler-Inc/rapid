import Other

struct Parcel<T> { var value: T }
func forward<T>(_ value: T) -> T { value }
extension Carrier {
    static var kind: Parcel<Self>.Type { Parcel<Self>.self }
    func make() -> Parcel<Int> { Parcel<Int>(value: 7) }
    func inferred() -> Parcel<Int> { Parcel(value: 9) }
    func mapped() -> Int { forward(7) }
    func reference() -> (Int) -> Int { forward }
}
class More: Layer {
    func make() -> Parcel<Int> { Parcel<Int>(value: 7) }
    struct Nested {
        func wrap() -> Parcel<Int> { Parcel<Int>(value: 9) }
    }
}
