struct Element { let count: Int }
typealias Payload = Element
protocol Group {
    associatedtype Element
    var first: Element { get }
}
struct Box {
    enum Child {
        case data(Payload)
        var value: Element? {
            guard case let .data(item) = self else { return nil }
            return item
        }
    }
}
extension Box: Group {
    var first: Child { .data(Payload(count: 9)) }
}
print(Box().first.value!.count)
