@propertyWrapper
struct Tracked<Value> {
    var stored: Value
    init(wrappedValue: Value) { stored = wrappedValue }
    var wrappedValue: Value {
        get { fatalError() }
        set { fatalError() }
    }
    static subscript<Owner: AnyObject>(
        _enclosingInstance owner: Owner,
        wrapped key: ReferenceWritableKeyPath<Owner, Value>,
        storage storageKey: ReferenceWritableKeyPath<Owner, Self>
    ) -> Value {
        get { owner[keyPath: storageKey].stored }
        set { owner[keyPath: storageKey].stored = newValue }
    }
}

actor Counter {
    @Tracked var number: Int = 40
    func tick() -> Int {
        number += 1
        return number
    }
}

let counter = Counter()
print(await counter.tick())
print(await counter.tick())
