func f() async -> Int { 3 }
func g() async throws -> Int { 4 }
let v = await f()
print(v, try await g())
let c = { @MainActor in v }
print(c())
