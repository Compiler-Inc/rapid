enum JobError: Error {
    case refused(String, code: Int)
}

class Job {
    static let maximumPriority = 9
    let name: String
    let priority: Int
    var completion: ((Job, Bool) -> Void)?

    init?(name: String, priority: Int = 5) {
        guard !name.isEmpty, priority <= Job.maximumPriority else { return nil }
        self.name = name
        self.priority = priority
    }

    func run() throws -> Double { 0.5 }
}

final class CopyJob: Job {
    var files: [String]

    init?(files: String..., priority: Int) {
        self.files = files
        super.init(name: "copy \(files.count)", priority: priority)
    }

    override func run() throws -> Double {
        if files.isEmpty { throw JobError.refused(name, code: -44) }
        return Double(files.count) * 2.25
    }
}

final class RetryJob: Job {
    private var failuresLeft: Int8 = 2

    override func run() throws -> Double {
        if failuresLeft > 0 {
            failuresLeft -= 1
            throw JobError.refused(name, code: Int(failuresLeft))
        }
        return try super.run() + 10
    }
}
