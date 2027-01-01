struct Failure: Error {
    var position: Int
    var message: String
}

@inline(never)
func firstMatch<T: Equatable>(_ input: [T], _ key: T) throws -> Int {
    func test(_ value: T, at i: Int) throws -> Bool {
        if value == key { return true }
        if i == 2 { throw Failure(position: i, message: "search limit") }
        return false
    }
    for i in input.indices {
        if try test(input[i], at: i) { return i }
    }
    throw Failure(position: input.count, message: "no match")
}

@inline(never)
func unwrap<T, E: Error>(_ value: T?, _ error: E) throws -> T {
    guard let x = value else { throw error }
    return x
}

let found = try? firstMatch([5, 4, 7, 9], 7)
precondition(found == 2)
do {
    _ = try firstMatch(["a", "b", "c", "d"], "d")
    preconditionFailure()
} catch let e as Failure {
    precondition(e.position == 2 && e.message == "search limit")
} catch { preconditionFailure() }
let error = Failure(position: 9, message: "an error with a retained message")
let value = try? unwrap(42, error)
precondition(value == 42)
do {
    let _: Int = try unwrap(nil, error)
    preconditionFailure()
} catch let e as Failure {
    precondition(e.position == 9 && e.message == error.message)
} catch { preconditionFailure() }
