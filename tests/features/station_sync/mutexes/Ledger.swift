import Synchronization

enum Upload: Sendable { case saved, tooLarge, rejected, later, lost(code: Int) }

final class Ledger: Sendable {
    struct Refused: Sendable {
        var names = Set<String>()
        var pages: [Int] = []
    }

    private struct Counts: Sendable {
        var saved = 0
        var refusals = 0
        var refused = Refused()
    }

    private let counts = Mutex(Counts())

    var saved: Int {
        counts.withLock { $0.saved }
    }

    var refusedTooOften: Bool {
        counts.withLock { $0.refusals >= 2 }
    }

    var refused: Refused {
        counts.withLock { $0.refused }
    }

    func note(_ upload: Upload) {
        counts.withLock { counts in
            switch upload {
            case .saved:
                counts.saved += 1
            case .tooLarge, .rejected:
                counts.refusals += 1
            case .later, .lost:
                break
            }
        }
    }

    func refuse(_ record: (inout Refused) -> Void) {
        counts.withLock { counts in
            record(&counts.refused)
        }
    }
}
