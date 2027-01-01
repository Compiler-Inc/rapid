class Holder<Value> {
    var value: Value
    let shelf: Int8

    init(value: Value, shelf: Int8) {
        self.value = value
        self.shelf = shelf
    }

    func label() -> String {
        return "shelf \(shelf)"
    }

    func replace(with value: Value) -> Value {
        let old = self.value
        self.value = value
        return old
    }
}

class CountingHolder<Value>: Holder<Value> {
    var changes = 100

    override func replace(with value: Value) -> Value {
        changes += 1
        return super.replace(with: value)
    }
}
