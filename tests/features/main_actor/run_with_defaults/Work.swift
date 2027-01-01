func three() async -> Int { await MainActor.run { 3 } }

func name() async throws -> String { try await MainActor.run(resultType: String.self) { "four" } }
