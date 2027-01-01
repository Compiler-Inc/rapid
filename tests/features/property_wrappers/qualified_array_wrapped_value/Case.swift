@propertyWrapper
struct BoxedArray<T> {
    var storage: [T]
    init(wrappedValue: [T]) { self.storage = wrappedValue }
    var wrappedValue: Swift.Array<T> {
        get { storage }
        set { storage = newValue }
    }
}

struct Holder {
    @BoxedArray
    var items: [Int]
}

func run() {
    var h = Holder(items: [3, 4, 5])
    print(h.items.count)
    h.items.append(6)
    print(h.items.reduce(0, +))
}
