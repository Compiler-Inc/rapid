func fixed<Value, Input>(_ value: @escaping @autoclosure () -> Value) -> (Input) -> Value {
    return { _ in value() }
}

func select<A, B>(_ value: A, _ failed: (Error) -> B, _ good: (A) throws -> B) -> B {
    do { return try good(value) }
    catch { return failed(error) }
}

func passed<T>(_ value: T) -> Bool {
    return select(value, fixed(false), fixed(true))
}

print(passed(5))
