@propertyWrapper
struct Tracked<Value> {
    private var current: Value
    private(set) var history: [Value]

    init(wrappedValue: Value) {
        current = wrappedValue
        history = []
    }

    var wrappedValue: Value {
        get { current }
        set {
            history.append(current)
            current = newValue
        }
    }

    var projectedValue: [Value] { history }

    mutating func undo() {
        if let last = history.popLast() {
            current = last
        }
    }
}
