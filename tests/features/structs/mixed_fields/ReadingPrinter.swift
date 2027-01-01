func firstHalf(_ reading: Reading) -> String {
    return "\(reading.channel) \(reading.value) \(reading.valid) \(reading.count)"
}

func secondHalf(_ reading: Reading) -> String {
    return "\(reading.flags) [\(reading.label)] \(reading.level) \(reading.total)"
}

func relabeled(_ reading: Reading, _ label: String) -> Reading {
    var result = reading
    result.label = label
    result.level = 17
    result.valid = !reading.valid
    return result
}
