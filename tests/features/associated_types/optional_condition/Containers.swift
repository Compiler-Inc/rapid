protocol Container {
    associatedtype Item
    var all: [Item] { get }
}
struct One<Item>: Container {
    var item: Item
    var all: [Item] { [item] }
}
extension Array: Container {
    typealias Item = Element
    var all: [Element] { self }
}
extension Optional: Container where Wrapped: Container {
    var all: [Wrapped.Item] { self?.all ?? [] }
}
extension Container where Item: Comparable {
    var top: Item? { all.max() }
}
