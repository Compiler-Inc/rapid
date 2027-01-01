final class JobQueue {
    private var waiting: [Job] = []
    private(set) var cost = 0.0
    private(set) var log: [String] = []

    func add(_ job: Job?) {
        guard let job else {
            log.append("invalid job")
            return
        }
        let index = waiting.firstIndex { $0.priority < job.priority } ?? waiting.count
        waiting.insert(job, at: index)
    }

    func drain(retries: Int) -> (done: Int, failed: Int) {
        var done = 0
        var failed = 0
        while !waiting.isEmpty {
            let job = waiting.removeFirst()
            let success = attempt(job, retries: job is RetryJob ? retries : 0)
            if success { done += 1 } else { failed += 1 }
            job.completion?(job, success)
        }
        return (done, failed)
    }

    private func attempt(_ job: Job, retries: Int) -> Bool {
        for round in 0...retries {
            do {
                let price = try job.run()
                cost += price
                log.append("\(job.name) ok \(price) round \(round)")
                return true
            } catch JobError.refused(let name, let code) {
                log.append("\(name) refused \(code)")
            } catch {
                log.append("unexpected")
            }
        }
        return false
    }
}
