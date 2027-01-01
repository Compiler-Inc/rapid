func fare(from start: Int, to end: Int, discount: Double = 0.25, bags: Int8 = 2) -> Double {
    let distance = Double(end - start)
    return distance * (1 - discount) + Double(bags) * 10
}

func ticket(_ name: String, seat: String = "any", note: String? = nil, _ urgent: Bool = false) -> String {
    return "\(name) [\(seat)] \(note ?? "-") \(urgent)"
}

func nextNumber(after value: Int, _ step: Int = standardStep()) -> Int {
    return value + step
}

func standardStep() -> Int {
    print("default step")
    return 25
}
