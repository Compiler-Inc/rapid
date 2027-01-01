struct Track {
    var position: (x: Double, y: Double)
    var marks: [(name: String, score: Int32)]
    var span: (start: Int8, end: (hour: Int, late: Bool))

    mutating func mark(_ name: String, _ score: Int32) {
        marks.append((name: name, score: score))
    }

    mutating func move(_ step: (Double, Double)) {
        position.x += step.0
        position.y += step.1
    }
}

func makeTrack() -> Track {
    return Track(position: (1.5, -2), marks: [], span: (start: -9, end: (hour: 1700, late: true)))
}
