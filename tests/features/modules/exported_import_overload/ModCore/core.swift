public struct BasePacket {
    public let value: Int
    public init(_ value: Int) { self.value = value }
}

public struct Transport {
    public init() {}
    public func send(_ packet: BasePacket) -> String { "base:\(packet.value)" }
}
