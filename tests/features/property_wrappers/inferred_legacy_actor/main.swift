@preconcurrency @MainActor
@propertyWrapper struct Tracked<Value> {
    var wrappedValue: Value
}

struct Sample {
    @Tracked var number: Int
    init(_ value: Int) { number = value }
}

func read() -> Int { Sample(13).number }
print(read())
