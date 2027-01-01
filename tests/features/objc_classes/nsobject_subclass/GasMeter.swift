import Foundation

final class GasMeter: Meter {
    var pressure: Double?
    var valves: [String]

    init(serial: Int, valves: [String]) {
        self.valves = valves
        super.init(serial: serial, label: "gas", reading: 100)
        step = -20
    }

    override func advance() {
        super.advance()
        pressure = (pressure ?? 1) * 1.5
    }

    override func report() -> String {
        return super.report() + " \(pressure ?? -1) \(valves.count)"
    }

    deinit {
        print("gas \(valves.joined(separator: "+"))")
    }
}

func run(_ meters: [Meter], times: Int) -> [String] {
    for meter in meters {
        for _ in 0..<times { meter.advance() }
    }
    return meters.map { $0.report() }
}
