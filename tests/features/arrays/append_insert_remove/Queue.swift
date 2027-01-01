struct Queue {
    private(set) var items: [String] = []

    mutating func join(_ name: String) {
        items.append(name)
    }

    mutating func cutIn(_ name: String, at index: Int) {
        items.insert(name, at: index)
    }

    mutating func serve() -> String? {
        return items.isEmpty ? nil : items.removeFirst()
    }

    mutating func leave(_ name: String) -> Bool {
        guard let index = items.firstIndex(of: name) else { return false }
        items.remove(at: index)
        return true
    }

    var ends: String {
        return (items.first ?? "-") + "/" + (items.last ?? "-")
    }
}
