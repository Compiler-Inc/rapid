public enum Level: Int { case low, high
    public init?(rawValue: String) { if rawValue == "low" { self = .low } else { return nil } }
}
public func level(_ i: Int) -> Level? { Level(rawValue: i) }
