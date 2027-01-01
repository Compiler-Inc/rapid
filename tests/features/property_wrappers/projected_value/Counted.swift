struct Usage {
    var writes: Int
    var last: String?
}

@propertyWrapper
struct Counted {
    private var text: String
    private var usage: Usage

    init(wrappedValue: String) {
        text = wrappedValue
        usage = Usage(writes: 0, last: nil)
    }

    var wrappedValue: String {
        get { text }
        set {
            usage.writes += 1
            usage.last = text
            text = newValue
        }
    }

    var projectedValue: Usage {
        get { usage }
        set { usage = newValue }
    }
}

@propertyWrapper
struct Positive {
    var projectedValue: Bool = true
    private var number: Double = 0.5

    var wrappedValue: Double {
        get { number }
        set {
            projectedValue = newValue > 0
            if projectedValue { number = newValue }
        }
    }

    init() {}
}
