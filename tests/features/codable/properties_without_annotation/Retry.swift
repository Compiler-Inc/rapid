import Foundation

public enum Level: String, Codable { case low, high }

public struct Limits: Codable {
    public var most = 3
}

public struct Retry: Codable {
    public var next = Date.distantPast
    public var level = Level.high
    public var id = UUID()
    public var limits = Limits()
    public var ratio = Double.pi
    public var host = Locale(identifier: "en_US")
    public let fixed = Level.low
    public init() {}
}
