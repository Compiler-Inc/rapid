import Foundation

struct Packet: Equatable {
    var kind: UInt8
    var length: UInt16
    var payload: Data

    func serialized() -> Data {
        var data = Data([kind])
        data.append(UInt8(length >> 8))
        data.append(UInt8(length & 0xff))
        data.append(payload)
        return data
    }

    init(kind: UInt8, payload: Data) {
        self.kind = kind
        self.length = UInt16(payload.count)
        self.payload = payload
    }

    init?(_ data: Data) {
        guard data.count >= 3 else { return nil }
        let bytes = [UInt8](data)
        kind = bytes[0]
        length = UInt16(bytes[1]) << 8 | UInt16(bytes[2])
        guard bytes.count == 3 + Int(length) else { return nil }
        payload = data.subdata(in: data.startIndex + 3..<data.endIndex)
    }
}
