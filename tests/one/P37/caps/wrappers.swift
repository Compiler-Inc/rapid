@propertyWrapper
struct Clamped {
    private var value = 0
    var wrappedValue: Int {
        get { return value }
        set { value = newValue < 9 ? newValue : 9 }
    }
}
struct Dial { @Clamped var level: Int }
