@propertyWrapper
struct OptFlag<Value> {
    var wrappedValue: Value
    init(wrappedValue: Value) { self.wrappedValue = wrappedValue }
}

extension OptFlag where Value == Bool? {
    init(wrappedValue: _OptionalNilComparisonType, tag: String) {
        self.wrappedValue = nil
    }
}

struct Options {
    @OptFlag(tag: "opt")
    var flag: Bool? = nil
}

func run() {
    let a = Options()
    let b = Options(flag: nil)
    print(a.flag as Any, b.flag as Any)
}
