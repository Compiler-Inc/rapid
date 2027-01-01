public let offset = 5
public enum Shared {
    public static let constant = 4
    nonisolated(unsafe) public static var number = offset + constant
}
