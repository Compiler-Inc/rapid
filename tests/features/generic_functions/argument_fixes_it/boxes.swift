class Cell { let tag: String; required init(_ tag: String) { self.tag = tag } }
final class RowCell: Cell {}

struct Registration<C: Cell, Item> {
    let fill: (C, Item) -> Void
    init(_ fill: @escaping (C, Item) -> Void) { self.fill = fill }
}

final class List {
    private(set) var made: [String] = []
    /* The registration says what C is, whatever the place makes of the result. */
    func cell<C: Cell, Item>(using registration: Registration<C, Item>, item: Item?) -> C {
        let cell = C("\(C.self)")
        if let item { registration.fill(cell, item) }
        made.append("\(C.self) \(type(of: cell))")
        return cell
    }
}

struct Wrapped<T> { let value: T }
func open<T>(_ box: Wrapped<T>) -> T { print("open", T.self); return box.value }
func same<T>(_ value: T) -> T { print("same", T.self); return value }
func pair<T>(_ a: T, _ b: T) -> [T] { print("pair", T.self); return [a, b] }
