protocol ItemSource {
    associatedtype Item
}

struct Slot<T> {}
extension Slot: ItemSource where T: Equatable {
    typealias Item = T
}

class Storage<Value> {
    var item: Value?
}

class Collector<Source: ItemSource>: Storage<Source.Item> {
    var count = 0
}

class Buffer<T: Equatable>: Collector<Slot<T>> {
    var label = "empty"
}

let small = Buffer<Int>()
small.item = 17
small.count = 2
small.label = "set"
print(small.item ?? 0, small.count, small.label)

let large = Buffer<String>()
large.item = "value"
print(large.item ?? "none", large.count, large.label)
