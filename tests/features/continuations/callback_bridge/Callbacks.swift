enum FetchError: Error {
    case refused(code: Int16)
}

struct Fetcher {
    let prefix: String

    func fetch(_ id: Int, completion: @escaping @Sendable (Result<String, FetchError>) -> Void) {
        let prefix = self.prefix
        Task {
            await Task.yield()
            if id < 0 {
                completion(.failure(.refused(code: Int16(id) * 3)))
            } else {
                completion(.success("\(prefix)\(id)"))
            }
        }
    }

    func size(_ text: String, completion: (Int, Double) -> Void) {
        completion(text.count, Double(text.count) / 2)
    }
}
