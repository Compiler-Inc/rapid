struct Toggles: OptionSet {
    let rawValue: Int

    static let muted = Toggles(rawValue: 2)
    static let looping = Toggles(rawValue: 16)
}

@propertyWrapper
struct Ranged<Value: Comparable> {
    private var value: Value
    private let range: ClosedRange<Value>

    init(wrappedValue: Value, _ range: ClosedRange<Value>) {
        self.range = range
        self.value = min(max(wrappedValue, range.lowerBound), range.upperBound)
    }

    var wrappedValue: Value {
        get { value }
        set { value = min(max(newValue, range.lowerBound), range.upperBound) }
    }

    var projectedValue: Bool {
        value == range.lowerBound || value == range.upperBound
    }
}
