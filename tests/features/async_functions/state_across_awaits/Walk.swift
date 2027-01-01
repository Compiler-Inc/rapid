struct Walk {
    var name: String
    var tiny: Int8
    var distance: Double
    var stops: [Int]
    var note: String?
}

func walk(name: String, legs: [Int]) async -> Walk {
    let trail = Trail()
    var tiny: Int8 = -7
    var distance = 64.0
    var stops: [Int] = []
    var note: String?
    trail.mark("start")
    for leg in legs {
        let waited = await pause(leg)
        stops.append(waited + leg)
        tiny += 2
        if leg == 0 {
            note = "rested after \(stops.count)"
            continue
        }
        distance = await half(distance)
        trail.mark("\(name) \(leg)")
    }
    let last = await pause(1)
    stops.append(last + Int(tiny))
    let full = name + " " + trail.marks.joined(separator: ",")
    return Walk(name: full, tiny: tiny, distance: distance, stops: stops, note: note)
}

func nested(_ depth: Int, _ text: String) async -> String {
    if depth == 0 { return text }
    let inner = await nested(depth - 1, text + "\(depth)")
    return "(" + inner + ")"
}
