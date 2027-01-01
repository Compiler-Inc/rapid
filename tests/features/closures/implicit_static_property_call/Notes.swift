struct Note {
    let body: String

    static func detail(because reason: String) -> Note {
        return Note(body: reason)
    }

    static let brief = Note.detail
    static let tagged: @Sendable (Int) -> Note = { n in Note(body: "#\(n)") }
}

func format(_ note: Note) -> String {
    return note.body
}
