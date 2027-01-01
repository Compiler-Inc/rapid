struct Stock {
    private var counts: [String: Int] = [:]

    var isEmpty: Bool { counts.isEmpty }
    var kinds: Int { counts.count }

    mutating func add(_ name: String, _ n: Int) {
        if let old = counts[name] {
            counts[name] = old + n
        } else {
            counts[name] = n
        }
    }

    mutating func remove(_ name: String) -> Int? {
        return counts.removeValue(forKey: name)
    }

    mutating func replace(_ name: String, with n: Int) -> Int? {
        return counts.updateValue(n, forKey: name)
    }

    func count(of name: String) -> Int {
        return counts[name] ?? 0
    }

    func listing() -> [String] {
        return counts.keys.sorted().map { "\($0)=\(count(of: $0))" }
    }
}
