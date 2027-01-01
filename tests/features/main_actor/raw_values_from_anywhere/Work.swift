import Foundation
/// The module's code is on the main actor by default. What the compiler derives for a raw type is not.
public enum Reason: String, Sendable, CaseIterable { case hangUp, dropped = "lost", moved }
enum Level: Int, Codable { case low = 1, high = 5 }
enum Side: CaseIterable { case left, right }

public nonisolated struct Event {
    public let reason: String
    public init(_ why: Reason) { reason = why.rawValue }
}
nonisolated func read(_ text: String) -> Reason? { Reason(rawValue: text) }
nonisolated func same(_ a: Reason, _ b: Reason) -> Bool { a == b }
nonisolated func level(_ n: Int) -> Int { (Level(rawValue: n) ?? .low).rawValue }
nonisolated func both() -> Int { Side.allCases.count + Reason.allCases.count }
nonisolated func written(_ level: Level) throws -> String { String(decoding: try JSONEncoder().encode([level]), as: UTF8.self) }

public func elsewhere() async -> [String] {
    await Task.detached { () -> [String] in
        [Event(.dropped).reason, "\(read("moved") == .moved) \(read("nothing") == nil)", "\(same(.moved, .hangUp))",
         "\(level(5)) \(level(7)) \(both())", (try? written(.high)) ?? "no"]
    }.value
}
