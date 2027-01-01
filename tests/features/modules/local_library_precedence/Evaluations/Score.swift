public struct ScoreLevel {
    public let points: Int
    public init(points: Int) { self.points = points }
    public func successor() -> Int { points + 1 }
}
