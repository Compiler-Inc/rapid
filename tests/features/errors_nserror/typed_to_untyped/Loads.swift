import Foundation

final class Problem: NSError, @unchecked Sendable {}

protocol Loads {
    func load() throws -> Int
}
