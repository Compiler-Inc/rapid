protocol Source {}
@propertyWrapper struct Slot<Owner, T> {
    var wrappedValue: T
    var projectedValue: Slot<Owner, T> { self }
}
extension Source { typealias Cell<T> = Slot<Self, T> }
struct Outer: Source {
    struct Inner {
        @Cell var n: Int = 4
    }
}
let cell: Slot<Outer, Int> = Outer.Inner().$n
print(cell.wrappedValue)
