import Foundation
public struct Dt {
    public let id: UUID
    public let at: Date
    public let end: Date?
    public init(id: UUID, at: Date, end: Date?) { self.id = id; self.at = at; self.end = end }
}
