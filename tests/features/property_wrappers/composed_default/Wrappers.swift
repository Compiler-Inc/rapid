@propertyWrapper
struct Counting<Value> {
    private(set) var writes = 0
    private var inner: Value

    init(wrappedValue: Value) {
        inner = wrappedValue
    }

    var wrappedValue: Value {
        get { inner }
        set {
            writes += 1
            inner = newValue
        }
    }
}

@propertyWrapper
struct Clipped {
    private var text: String
    private let limit: Int

    init(wrappedValue: String, limit: Int) {
        self.limit = limit
        self.text = String(wrappedValue.prefix(limit))
    }

    var wrappedValue: String {
        get { text }
        set { text = String(newValue.prefix(limit)) }
    }
}
