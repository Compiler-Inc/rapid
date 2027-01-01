@propertyWrapper
struct NonNegative {
    private var stored: Int
    private(set) var rejected: Int8

    init() {
        stored = 4
        rejected = 0
    }

    var wrappedValue: Int {
        get { stored }
        set {
            if newValue < 0 {
                rejected += 1
                stored = 0
            } else {
                stored = newValue
            }
        }
    }
}
