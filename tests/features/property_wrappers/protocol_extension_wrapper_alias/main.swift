protocol BaseFields {}
protocol BaseSchema: BaseFields {}
protocol Entity: BaseSchema {}

@propertyWrapper
final class CellBox<Owner: BaseFields, Value> {
    var key: String
    var value: Value?
    init(key: String) {
        self.key = key
        self.value = nil
    }
    var wrappedValue: Value {
        get { self.value! }
        set { self.value = newValue }
    }
    var projectedValue: CellBox<Owner, Value> {
        self
    }
}

extension BaseFields {
    typealias Cell<Value> = CellBox<Self, Value>
}

extension Entity {
    typealias Tag<Value> = CellBox<Self, Value>
}

final class Item: Entity {
    @Cell(key: "title") var title: String
    @Tag(key: "label") var label: Int
    init(title: String, label: Int) {
        self.title = title
        self.label = label
    }
}

let item = Item(title: "alpha", label: 7)
print("\(item.title):\(item.label)")
