struct Reading {
    let sensor: String
    let id: Int8
    let value: Double
    let ok: Bool
    let note: String?
}

func line(_ r: Reading) -> String {
    return "\(r.sensor)#\(r.id): \(r.value) ok=\(r.ok) note=\(r.note ?? "none")"
}

func arithmetic(_ a: Int, _ b: Int) -> String {
    return "\(a) + \(b) = \(a + b), \(a) * \(b) = \(a * b)"
}
