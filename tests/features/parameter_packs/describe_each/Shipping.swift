func shipment(_ number: Int8) -> [String] {
    return describeAll(Crate(weight: 12.5, label: "tiles"), Pin(number: number), Crate(weight: -1, label: ""))
}

func ticket(_ name: String, _ count: Int) -> String {
    let parts = grouped(name, count, count > 10, Pin(number: 3))
    return "\(parts.0) \(parts.1) \(parts.2) \(parts.3.number)"
}

func fieldSizes() -> [Int] {
    return sizes(Int8(1), 2.0, true, 40)
}
