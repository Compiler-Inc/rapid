class Member {
    let name: String
    let age: Int

    init?(name: String, age: Int) {
        if name.isEmpty { return nil }
        self.name = name
        self.age = age
        if age < 0 { return nil }
    }

    convenience init?(line: String) {
        let parts = line.split(separator: ",")
        guard parts.count == 2, let age = Int(parts[1]) else { return nil }
        self.init(name: String(parts[0]), age: age)
    }

    func badge() -> String { "\(name) \(age)" }
}
