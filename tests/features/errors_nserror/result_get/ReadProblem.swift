import Foundation

func read(problem result: Result<Int, Problem>) throws -> Int {
    return try result.get()
}
