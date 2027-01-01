final class Journal {
    private(set) var lines: [String] = []

    func add(_ line: String) {
        lines.append(line)
    }
}

@propertyWrapper
struct Logged {
    private var value: Int
    private let name: String
    private let journal: Journal

    init(wrappedValue: Int, _ name: String, _ journal: Journal) {
        self.value = wrappedValue
        self.name = name
        self.journal = journal
    }

    var wrappedValue: Int {
        get {
            journal.add("get \(name) \(value)")
            return value
        }
        set {
            journal.add("set \(name) \(value) to \(newValue)")
            value = newValue
        }
    }
}
