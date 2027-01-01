import Foundation

func read(url result: Result<Int, URLError>) throws -> Int {
    return try result.get()
}
