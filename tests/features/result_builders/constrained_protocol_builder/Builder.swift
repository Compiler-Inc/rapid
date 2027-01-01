protocol Marker {}

protocol ProtoBuilder {
    associatedtype Item
}

extension ProtoBuilder {
    static func buildBlock(_ items: Item...) -> [Item] { items }
}

extension ProtoBuilder where Item: Marker {
    static func buildBlock(_ items: Item...) -> [Item] { items }
}

@resultBuilder
struct IntListBuilder: ProtoBuilder {
    typealias Item = Int
}

struct Holder {
    let make: () -> [Int]
    init(@IntListBuilder _ make: @escaping () -> [Int]) {
        self.make = make
    }
}

func runBuilderCheck() -> Int {
    let h = Holder { [1, 2].reduce(0, +) }
    return h.make().count
}
