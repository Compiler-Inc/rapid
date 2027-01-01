import Foundation

struct Batch: Sendable {
    struct Item: Sendable, Equatable { let name: String; let value: Double? }
    enum Content: Sendable {
        case days([Int])
        case window(start: Date, end: Date, items: [Item])
        case items(type: String, added: [Item], deleted: [String])
    }
    let owner: String
    let content: Content
}

enum Answer: Sendable { case saved, tooLarge, rejected, signedOut, otherUser, later }

struct Locked: Error {}

protocol Uploading: Sendable {
    func send(_ batch: Batch) async -> Answer
}

protocol Library: Sendable {
    func items(of kind: String, from start: Int, to end: Int) async throws -> [Batch.Item]
    func watch(_ kinds: [String], onCall: @escaping @Sendable (Int) async -> Void) async
}
