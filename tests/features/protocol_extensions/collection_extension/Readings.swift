func smoothed(_ values: [Int]) -> String {
    var copy = values
    let removed = copy.removeRepeats()
    return "removed \(removed), kept \(copy), average \(copy.average)"
}

func alternate(_ text: String) -> String {
    return String(text.everyOther())
}
