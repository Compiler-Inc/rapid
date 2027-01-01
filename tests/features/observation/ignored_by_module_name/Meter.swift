import Observation

/* '@Observable' sees only the bare mark; the one with the module in front is right where nothing is observed anyway. */
@Observable
final class Meter {
    @Observation.ObservationIgnored let unit = "kW"
    @Observation.ObservationIgnored var text: String { "\(value) \(unit)" }
    @Observation.ObservationIgnored nonisolated(unsafe) static var made = 0
    @ObservationIgnored @Observation.ObservationIgnored var reads = 0
    @Observation.ObservationIgnored @ObservationIgnored var notes: [String] = []
    var value = 1

    init() { Meter.made += 1 }
}
