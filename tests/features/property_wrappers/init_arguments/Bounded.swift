@propertyWrapper
struct Bounded {
    private var value: Int
    let low: Int
    let high: Int16

    init(wrappedValue: Int, low: Int, high: Int16) {
        self.low = low
        self.high = high
        self.value = min(max(wrappedValue, low), Int(high))
    }

    init(low: Int, high: Int16) {
        self.init(wrappedValue: low, low: low, high: high)
    }

    var wrappedValue: Int {
        get { value }
        set { value = min(max(newValue, low), Int(high)) }
    }
}
