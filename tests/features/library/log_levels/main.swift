import Foundation
import OSLog

write(1, .light, nil)
write(2, .heavy, .error)
let store = try OSLogStore(scope: .currentProcessIdentifier)
for case let entry as OSLogEntryLog in try store.getEntries(matching: NSPredicate(format: "subsystem == %@", "tests.log-levels")) {
    print(entry.category, entry.level.rawValue, entry.composedMessage)
}
