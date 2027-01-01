class Node<T> {
    var value: T
    var next: Node<T>?
    init(_ value: T) { self.value = value }
    func label() -> String { "node \(value)" }
    func put(_ t: T) { value = t }
    func map<U>(_ f: (T) -> U) -> U { f(value) }
}

class Row<A>: Node<[A]> {
    override func label() -> String { "row \(value.count)" }
}
