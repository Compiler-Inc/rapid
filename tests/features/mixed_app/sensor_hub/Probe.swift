import Foundation

@objc protocol ProbeDelegate: AnyObject {
    func probe(_ probe: Probe, measured value: Double)
    @objc optional func probeWentQuiet(_ probe: Probe)
}

final class Probe: NSObject {
    @objc let name: String
    @objc var offset: Double
    weak var delegate: (any ProbeDelegate)?

    init(name: String, offset: Double) {
        self.name = name
        self.offset = offset
    }

    override var description: String { "probe \(name)" }

    func feed(_ raw: [Double?]) {
        for value in raw {
            if let value {
                delegate?.probe(self, measured: value + offset)
            } else {
                delegate?.probeWentQuiet?(self)
            }
        }
    }
}

struct Snapshot: Codable, Equatable {
    var latest: [String: Double]
    var silent: Int
    var note: String?
}
