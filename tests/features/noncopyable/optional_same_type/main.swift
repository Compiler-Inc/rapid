struct Token: ~Copyable {
    var number: Int
}

struct Slot<Value>: ~Copyable where Value: ~Copyable {
    let value: Value

    init(_ value: consuming Value) {
        self.value = value
    }
}

extension Slot where Value: ~Copyable {
    init<T>() where Value == T?, T: ~Copyable {
        self.init(nil)
    }
}

func check() {
    let empty = Slot<Token?>()
    let full = Slot<Token?>(Token(number: 7))
    print(empty.value == nil)
    print(full.value?.number ?? -1)
    print(Slot<Int?>().value == nil)
}

check()
