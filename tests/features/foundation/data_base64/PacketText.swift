import Foundation

func hex(_ data: Data) -> String {
    let digits = Array("0123456789abcdef")
    var text = ""
    for byte in data {
        text.append(digits[Int(byte >> 4)])
        text.append(digits[Int(byte & 15)])
    }
    return text
}

func armored(_ packet: Packet) -> String {
    return packet.serialized().base64EncodedString()
}

func packet(fromArmored text: String) -> Packet? {
    guard let data = Data(base64Encoded: text) else { return nil }
    return Packet(data)
}

func checksum(_ data: Data) -> Int {
    return data.withUnsafeBytes { buffer in
        buffer.reduce(0) { ($0 * 31 + Int($1)) % 65521 }
    }
}
