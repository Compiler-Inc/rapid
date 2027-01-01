enum Fault: Error { case invalid }

class Record<Value> {
    let value: Value
    init<Input, Failure: Error>(_ x: Input, transform: (Input) throws(Failure) -> Value) throws(Failure) {
        value = try transform(x)
    }
}

final class Limited: Record<Int> {}

func positive(_ x: Int) throws(Fault) -> Int {
    if x < 0 { throw .invalid }
    return x
}

print(Limited("a") { $0.count }.value)
do {
    let bad = try Limited(-1, transform: positive)
    print(bad.value)
} catch {
    print("rejected")
}
