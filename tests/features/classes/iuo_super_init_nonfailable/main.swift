class Parent {
    let value: Int
    init!(value: Int) {
        if value < 0 { return nil }
        self.value = value
    }
}

class Child: Parent {
    override init(value: Int) {
        super.init(value: value)
    }
}

print(Child(value: 11).value)
