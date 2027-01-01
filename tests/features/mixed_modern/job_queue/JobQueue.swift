actor JobQueue {
    private var waiting: [any Job] = []
    private var results: [String: Result<Double, any Error>] = [:]

    func add(_ job: any Job) {
        waiting.append(job)
    }

    func runAll() async -> Int {
        let batch = waiting
        waiting = []
        await withTaskGroup(of: (String, Result<Double, any Error>).self) { group in
            for job in batch {
                group.addTask {
                    do {
                        return (job.name, .success(try await job.run()))
                    } catch {
                        return (job.name, .failure(error))
                    }
                }
            }
            for await (name, result) in group {
                results[name] = result
            }
        }
        return batch.count
    }

    func report() -> [String] {
        return results.keys.sorted().compactMap { name in
            switch results[name] {
            case .success(let value)?: return "\(name): \(value)"
            case .failure(let error)?: return "\(name): \(error)"
            case nil: return nil
            }
        }
    }
}
