import Foundation

struct Device: Identifiable, Hashable {
    let id: UUID
    var slot: Int8
    var name: String

    init?(idText: String, slot: Int8, name: String) {
        guard let id = UUID(uuidString: idText) else { return nil }
        self.id = id
        self.slot = slot
        self.name = name
    }

    var shortID: String {
        return String(id.uuidString.prefix(8))
    }

    var firstAndLastByte: (UInt8, UInt8) {
        return (id.uuid.0, id.uuid.15)
    }
}
