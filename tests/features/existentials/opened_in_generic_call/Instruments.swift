protocol Instrument {
    associatedtype Note
    var notes: [Note] { get }
    func pitch(of note: Note) -> Int
}

struct Drum: Instrument {
    let notes: [Bool]

    func pitch(of note: Bool) -> Int {
        return note ? 11 : 5
    }
}

struct Flute: Instrument {
    let breath: Double
    let notes: [String]

    func pitch(of note: String) -> Int {
        return note.count * 100 + Int(breath)
    }
}
