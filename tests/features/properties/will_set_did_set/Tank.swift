final class Journal {
    var lines: [String] = []
}

struct Tank {
    let journal: Journal

    var level: Int = 5 {
        willSet {
            journal.lines.append("will \(level) -> \(newValue)")
        }
        didSet {
            journal.lines.append("did \(oldValue) -> \(level)")
            if level > 100 {
                level = 100
            }
        }
    }

    var label: String = "tank" {
        didSet(previous) {
            changes += previous == label ? 0 : 1
        }
    }

    var changes: Int8 = 0

    init(journal: Journal, level: Int) {
        self.journal = journal
        self.level = level
    }
}
