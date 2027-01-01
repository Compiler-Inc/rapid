struct Late: Error { var by: Int }
let sum = await offActor { (1...10).reduce(0, +) }
print(sum)
let words = await offActor(priority: .high) { ["a", "b"].map { $0 + "!" } }
print(words)
do {
    print(try await offActorThrowing { 2.5 })
    _ = try await offActorThrowing { () async throws -> String in throw Late(by: 7) }
} catch {
    print(error)
}
