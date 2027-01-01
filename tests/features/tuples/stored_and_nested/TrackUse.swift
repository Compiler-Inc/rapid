func best(_ track: Track) -> (name: String, score: Int32)? {
    var result: (name: String, score: Int32)?
    for mark in track.marks {
        if let current = result, current.score >= mark.score { continue }
        result = mark
    }
    return result
}

func total(_ track: Track) -> Int32 {
    var sum: Int32 = 0
    for (_, score) in track.marks {
        sum += score
    }
    return sum
}

func delay(_ track: inout Track, hours: Int) {
    track.span.end.hour += hours
    track.span.end.late.toggle()
    track.span.start -= 1
}
