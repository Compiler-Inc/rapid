struct TrivialReader {
    var stored: Int
    var text: String

    var value: Int {
        _read { yield stored }
    }

    var constant: Int {
        _read { yield 7 }
    }

    var label: String {
        _read { yield text }
    }

    subscript(_ offset: Int) -> Int {
        _read { yield stored + offset }
    }
}

func readAll(_ r: TrivialReader) -> String {
    return "\(r.value) \(r.constant) \(r.label) \(r[3])"
}
