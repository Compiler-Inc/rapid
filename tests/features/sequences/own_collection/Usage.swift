func joined(_ ring: Ring) -> String {
    var out = ""
    for item in ring {
        out += item + "."
    }
    return out
}

func facts(_ ring: Ring) -> String {
    return "\(ring.count) \(ring.isEmpty) \(ring.first ?? "none")"
}

func position(_ ring: Ring, of name: String) -> Int {
    return ring.firstIndex(of: name) ?? -1
}

func pieces(_ ring: Ring) -> [String] {
    let tail = ring.dropFirst(2)
    let front = ring.prefix(2)
    return [tail.joined(separator: "+"), front.joined(separator: "+"), ring[1..<3].joined(separator: "+")]
}
