import Foundation

struct DeviceIndex {
    private var byID: [UUID: Device] = [:]

    init() {}

    var count: Int { byID.count }

    mutating func insert(_ device: Device) -> Device? {
        let old = byID[device.id]
        byID[device.id] = device
        return old
    }

    func find(_ id: UUID) -> Device? {
        return byID[id]
    }

    func ids() -> [String] {
        return byID.keys.map { $0.uuidString }.sorted()
    }
}

func patternID(_ seed: UInt8) -> UUID {
    return UUID(uuid: (seed, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, seed &+ 15))
}
