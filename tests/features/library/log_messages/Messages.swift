import os
import OSLog
import Foundation

struct Seat: CustomStringConvertible { let row: Int; var description: String { "seat \(row)" } }
struct Broken: Error { let code: Int }

let log = Logger(subsystem: "tests.log-messages", category: "all")

func write() {
    let n = 7, name = "ab", small: UInt8 = 3, wide: Int64 = -9, on = true, part = 1.5, seat = Seat(row: 4)
    log.notice("plain text, 100% of it")
    log.notice("\(n)")
    log.notice("a \(n) b \(name) c")
    log.error("\(name, privacy: .public) and \(name, privacy: .private(mask: .hash))")
    log.fault("\(small) \(wide, privacy: .public) \(on) \(part, format: .fixed(precision: 2))")
    log.warning("\(seat, privacy: .public) \(Int.self, privacy: .public)")
    log.log(level: .error, "\(UInt(9), format: .hex(includePrefix: true), align: .right(columns: 8))|")
    log.log("\(String(describing: Broken(code: 2)), privacy: .public)")
    os_log(.default, log: OSLog(subsystem: "tests.log-messages", category: "old"), "\(n) from the function")
}

func read() throws {
    let store = try OSLogStore(scope: .currentProcessIdentifier)
    let mine = NSPredicate(format: "subsystem == %@", "tests.log-messages")
    for case let entry as OSLogEntryLog in try store.getEntries(matching: mine) {
        print(entry.category, entry.level.rawValue, entry.formatString.contains("hash") ? "masked" : entry.composedMessage, entry.formatString)
    }
}
