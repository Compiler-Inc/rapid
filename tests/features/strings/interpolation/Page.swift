enum Side {
    case left, right
}

struct Size: CustomStringConvertible {
    var width: Int
    var height: Float
    var description: String { "<\(width)x\(height)>" }
}

func page(_ readings: [Reading], _ side: Side) -> String {
    var text = "side \(side), \(readings.count) reading\(readings.count == 1 ? "" : "s")"
    for (i, reading) in readings.enumerated() {
        text += "\n\(i): \(line(reading))"
    }
    return text
}

func containers(_ size: Size) -> String {
    let list = [size.width, -size.width]
    let pair = (size.width, "w")
    return "\(size) \(list) \(pair) \([size]) \(UInt8.max) \(Character("z"))"
}
