import Foundation
import OSLog

enum Ending: Sendable { case done, stopped, signedOut, otherUser }

struct Phases: Sendable { let hot: Int; let cold: Int }

struct Timing {
    static let log = Logger(subsystem: "station", category: "Timing")

    func record(_ ending: Ending, phases: Phases, isInitial: Bool) throws -> [String] {
        let total = phases.hot + phases.cold
        let result = String(describing: ending)
        Self.log.info(
            """
            Sync: \(result, privacy: .public), \(phases.hot, privacy: .public) hot \
            (cold=\(phases.cold, privacy: .public)ms total=\(total, privacy: .public)ms)
            """
        )
        let status: Report.Status = switch ending {
        case .done: .completed
        case .stopped: .cancelled
        case .signedOut, .otherUser: .aborted
        }
        let report = makeReport(ending, status: status, phases: phases, isInitial: isInitial)
        let line = try Tracer.trace(SyncEvent(
            durationMs: total,
            status: status.rawValue,
            initialSync: isInitial ? "true" : "false"
        ))
        return [line, report.name, report.status.rawValue, "\(report.tags.sorted { $0.key < $1.key })", "\(report.measurements.count)"]
    }

    private func makeReport(_ ending: Ending, status: Report.Status, phases: Phases, isInitial: Bool) -> Report {
        Report(
            name: "station.sync",
            status: status,
            tags: ["outcome": String(describing: ending), "initial": isInitial ? "true" : "false"],
            measurements: ["hot": phases.hot, "cold": phases.cold]
        )
    }
}

private struct SyncEvent: Event {
    static let name = "station_sync"

    let durationMs: Int
    let status: String
    let initialSync: String

    enum CodingKeys: String, CodingKey {
        case durationMs = "duration_ms"
        case status
        case initialSync = "initial_sync"
    }
}
