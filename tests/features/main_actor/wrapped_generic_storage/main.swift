@propertyWrapper
struct Field<Value> {
    var wrappedValue: Value
}

@MainActor
struct Entry {
    @Field var number: Int
    func read() -> Int { number }
}

@propertyWrapper
struct Transferable<Value: Sendable> {
    var wrappedValue: Value
}

@MainActor
struct Counter {
    @Transferable var count: Int
}

nonisolated func makeCounter() -> Counter { Counter(count: 7) }

@MainActor
func check() {
    print(Entry(number: 42).read(), makeCounter().count)
}

await check()
