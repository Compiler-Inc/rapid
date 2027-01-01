func melody<I: Instrument>(of instrument: I) -> [Int] {
    var result: [Int] = []
    for note in instrument.notes {
        result.append(instrument.pitch(of: note))
    }
    return result
}

func slots<I: Instrument>(_ instrument: I, doubled: Bool) -> Int {
    return MemoryLayout<I.Note>.size * (doubled ? 2 : 1)
}

func perform(_ band: [any Instrument]) -> [String] {
    var lines: [String] = []
    for member in band {
        lines.append("\(melody(of: member)) \(slots(member, doubled: true))")
    }
    return lines
}
