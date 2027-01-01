import Foundation
import os

protocol Event: Encodable, Sendable {
    static var name: String { get }
}

struct Report: Sendable {
    enum Status: String, Sendable { case completed, cancelled, aborted }
    let name: String
    let status: Status
    let tags: [String: String]
    let measurements: [String: Int]
}

enum Tracer {
    static func trace<E: Event>(_ event: E) throws -> String {
        let encoder = JSONEncoder()
        encoder.outputFormatting = .sortedKeys
        return E.name + " " + String(decoding: try encoder.encode(event), as: UTF8.self)
    }
}
