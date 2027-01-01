import Foundation

func throwURL(_ code: Int) throws -> Int {
    if code > 0 { throw URLError(.badURL) }
    return code
}
