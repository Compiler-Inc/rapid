enum NetworkFailure: Error {
    case status(Int)
    case timeout(seconds: Double, host: String)
    case offline
}

struct FormatFailure: Error {
    let line: Int
    let reason: String
}

func load(_ page: Int) throws -> String {
    switch page {
    case 0: throw NetworkFailure.offline
    case 1...99: return "page \(page)"
    case 100..<400: throw FormatFailure(line: page - 90, reason: "missing title")
    case 400..<600: throw NetworkFailure.status(page)
    default: throw NetworkFailure.timeout(seconds: Double(page) / 4, host: "north")
    }
}
