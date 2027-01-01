import Foundation

func laterProblem(_ code: Int) async throws -> Int {
    if code > 0 { throw Problem(domain: "later", code: code) }
    return code
}

func laterURL(_ code: Int) async throws -> Int {
    if code > 0 { throw URLError(.timedOut) }
    return code
}
