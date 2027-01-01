import Foundation

public struct Ticket: Hashable {
    public let id = UUID(uuidString: "6BA7B810-9DAD-11D1-80B4-00C04FD430C8")!
    public var phase = Phase.off
    public var allowance = Allowance()
    public var starts = Date(timeIntervalSince1970: 0)
    private var history = newest()
    var lookup = ["a": Phase.on(1)]
    var doubled = [1, 2].map { $0 * 2 }
    public init() {}
    public mutating func log() { history.append(Allowance()) }
}

public struct Pair<T> {
    public var first: T
    public var spare = Optional<T>.none
    public init(_ first: T) { self.first = first }
}
extension Pair: Equatable where T: Equatable {}

public enum Seat: Equatable {
    case none
    case taken(Ticket, by: Pair<Phase>?)
}
