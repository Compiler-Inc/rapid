struct Reading {
    var channel: Int8
    var value: Double
    var valid: Bool
    var count: Int32
    var flags: UInt16
    var label: String
    var level: UInt8
    var total: Int
}

func makeReading(channel: Int8, label: String) -> Reading {
    return Reading(
        channel: channel,
        value: Double(channel) * 1.5,
        valid: channel < 0,
        count: Int32(channel) * 1000,
        flags: 0xBEEF,
        label: label,
        level: 200,
        total: Int(channel) * 1_000_000_000_000
    )
}
