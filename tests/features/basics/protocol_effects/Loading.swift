import Foundation

public protocol Loading: Sendable {
    func load(_ key: String) async throws -> Int
    func size() async -> Int
    func check(_ value: Int) throws
    var label: String { get }
    static func standard() throws -> Int
}
