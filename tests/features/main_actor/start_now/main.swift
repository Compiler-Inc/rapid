struct Stop: Error {}
var log: [String] = []
let first = MainActor.begin { () async -> Int in
    log.append("one")
    await Task.yield()
    log.append("three")
    return 3
}
log.append("two")
print(try await first.value, log)
let second = MainActor.begin { () async throws -> Int in throw Stop() }
do { print(try await second.value) } catch { print(error) }
