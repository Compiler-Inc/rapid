struct Runner {
    let result: Int
    init(_ fn: () -> Int) {
        self.result = fn()
    }
}

struct SendableRunner {
    let result: Int
    init(_ fn: @Sendable () -> Int) {
        self.result = fn()
    }
}

struct Note {
    var text: String
    func length() -> Int { text.utf8.count }
}

func runNoEsc(_ fn: borrowing () -> Int) -> Int {
    Runner(fn).result
}

func runSendableNoEsc(_ fn: borrowing @Sendable () -> Int) -> Int {
    SendableRunner(fn).result
}

func readForced(_ note: borrowing Note?) -> Int {
    note!.length()
}

func readOptional(_ note: borrowing Note?) -> Int? {
    note?.length()
}

func takeBorrowedNote(_ note: borrowing Note) -> Int {
    note.length() + 1
}

func passForcedNote(_ note: borrowing Note?) -> Int {
    takeBorrowedNote(note!)
}
