struct Note {
    let id: Int
    @Counted var title: String = "blank"
    @Positive var weight: Double

    init(id: Int) {
        self.id = id
    }

    mutating func rename(_ names: [String]) {
        for name in names {
            title = name
        }
    }

    mutating func forget() {
        $title.writes = -1
        $title.last = nil
    }
}

func status(_ note: Note) -> String {
    let last = note.$title.last ?? "none"
    return "\(note.id) \(note.title) \(note.$title.writes) \(last) \(note.weight) \(note.$weight)"
}
