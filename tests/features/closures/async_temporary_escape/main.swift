func relay<T>(_ action: () async throws -> T) async throws -> T {
    try await action()
}
func forward<T>(_ action: () async throws -> T) async throws -> T {
    try await withoutActuallyEscaping(action) { escaped in
        let copy = escaped
        return try await relay { try await copy() }
    }
}
func answer() async throws -> Int { 7 }
print(try await forward(answer))
