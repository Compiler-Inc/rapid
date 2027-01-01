extension Fetcher {
    func fetch(_ id: Int) async throws -> String {
        try await withCheckedThrowingContinuation { continuation in
            fetch(id) { result in
                switch result {
                case .success(let text):
                    continuation.resume(returning: text)
                case .failure(let error):
                    continuation.resume(throwing: error)
                }
            }
        }
    }

    func size(_ text: String) async -> (Int, Double) {
        await withCheckedContinuation { continuation in
            size(text) { count, half in
                continuation.resume(returning: (count, half))
            }
        }
    }
}

func fetchAll(_ ids: [Int], with fetcher: Fetcher) async -> [String] {
    var lines: [String] = []
    for id in ids {
        do {
            let text = try await fetcher.fetch(id)
            let (count, half) = await fetcher.size(text)
            lines.append("\(text) \(count) \(half)")
        } catch {
            lines.append("error \(error)")
        }
    }
    return lines
}
