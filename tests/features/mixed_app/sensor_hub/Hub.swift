import Combine
import Foundation

final class Hub: NSObject, ProbeDelegate {
    let alarms = PassthroughSubject<String, Never>()
    let limit: Double
    private(set) var snapshot = Snapshot(latest: [:], silent: 0)
    private var probes: [Probe] = []

    init(limit: Double) {
        self.limit = limit
    }

    func attach(_ probe: Probe) {
        probe.delegate = self
        probes.append(probe)
    }

    func calibrate(by amount: Double) {
        for probe in probes {
            let old = probe.value(forKey: "offset") as? Double ?? 0
            probe.setValue(old + amount, forKey: "offset")
        }
    }

    func probe(_ probe: Probe, measured value: Double) {
        snapshot.latest[probe.name] = value
        if value > limit { alarms.send("\(probe) over by \(value - limit)") }
    }

    func probeWentQuiet(_ probe: Probe) {
        snapshot.silent += 1
        snapshot.note = "\(probe) quiet"
    }

    func export() throws -> String {
        let encoder = JSONEncoder()
        encoder.outputFormatting = [.sortedKeys]
        return String(decoding: try encoder.encode(snapshot), as: UTF8.self)
    }

    deinit {
        print("hub closed with \(probes.count) probes")
    }
}
