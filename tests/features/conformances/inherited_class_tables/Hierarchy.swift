protocol Holder {
    associatedtype Item
    func fetch() -> Item
}
protocol Checked: Holder {}

class Storage<T: Equatable>: Holder {
    typealias Item = T
    let value: T
    init(_ value: T) { self.value = value }
    func fetch() -> T { value }
}
class Box<T: Equatable>: Storage<T>, Checked {}
class Text: Storage<String>, Checked {}
class Group<T: Equatable>: Storage<[T]>, Checked {}
