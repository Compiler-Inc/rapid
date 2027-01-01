@discardableResult
func action(_ number: Int) async throws -> () -> Void {
    print(number)
    return { print(number + 1) }
}

try await action(1)
let next = try await action(2)
next()
