import Foundation

public enum Dot: Int, Sendable, Equatable {
    case empty = 0
    case awake = 1
    case deep = 5
}

public struct Snapshot: Sendable, Equatable {
    public struct Night: Sendable, Equatable {
        public let count: Int
        public let labels: [String]
        public let dots: [[Dot]]

        public init(count: Int, labels: [String], dots: [[Dot]]) {
            self.count = count
            self.labels = labels
            self.dots = dots
        }
    }

    public struct Walk: Sendable, Equatable {
        public let steps: [Int]
        public let floors: Int?
        public let kilometers: Double?

        public init(steps: [Int], floors: Int?, kilometers: Double?) {
            self.steps = steps
            self.floors = floors
            self.kilometers = kilometers
        }
    }

    public let night: Night?
    public let walk: Walk?

    public init(night: Night? = nil, walk: Walk? = nil) {
        self.night = night
        self.walk = walk
    }

    public var isEmpty: Bool {
        night == nil && walk == nil
    }

    public var parts: Int {
        (night != nil ? 1 : 0) + (walk != nil ? 1 : 0)
    }

    public static let empty = Snapshot()

    public static let rich = Snapshot(
        night: Night(count: 2, labels: ["a", "b"], dots: [Self.row("..ad"), Self.row("da..")]),
        walk: Walk(steps: [1, 2], floors: 9, kilometers: 6.1)
    )

    private static func row(_ pattern: String) -> [Dot] {
        pattern.map { char in
            switch char {
            case "d": .deep
            case "a": .awake
            default: .empty
            }
        }
    }
}
