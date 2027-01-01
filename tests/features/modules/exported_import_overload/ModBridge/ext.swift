import ModCore

extension Transport {
    public func send(_ packet: AltPacket) -> String { "alt:\(packet.label)" }
}
