struct Cell<T> {
    let value: T
    func join<U>(with other: Cell<U>) -> Cell<(T, U)> {
        Cell<(T, U)>(value: (value, other.value))
    }
}
struct Holder<T> {
    let cell: Cell<T>
    func apply<U, V>(_ f: @escaping (Cell<T>) -> (Cell<U>) -> Cell<V>) -> (Holder<U>) -> Holder<V> {
        { Holder<V>(cell: f(cell)($0.cell)) }
    }
    func join<U>(with other: Holder<U>) -> Holder<(T, U)> {
        return apply(Cell.join(with:))(other)
    }
}
let pair = Holder(cell: Cell(value: 4)).join(with: Holder(cell: Cell(value: "hi")))
print(pair.cell.value)
