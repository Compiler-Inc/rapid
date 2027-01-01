enum JobError: Error {
    case failed(name: String, code: Int)
}

protocol Job: Sendable {
    var name: String { get }
    func run() async throws -> Double
}

struct Resize: Job {
    let name: String
    var width: Double
    var factor: Double

    func run() async throws -> Double {
        await Task.yield()
        return width * factor
    }
}

struct Upload: Job {
    var parts: Int
    var broken: Int?

    var name: String { "upload \(parts)" }

    func run() async throws -> Double {
        for part in 1...parts {
            await Task.yield()
            if part == broken { throw JobError.failed(name: name, code: part * -11) }
        }
        return Double(parts) + 0.5
    }
}
