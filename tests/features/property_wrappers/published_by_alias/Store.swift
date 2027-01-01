import Foundation

/* Only an alias in the imported module names these types; their own module is not imported. */
final class Counter: ObservableObject {
    @Published var count = 0
    @Published private(set) var names: [String] = []
    @Published var note: String?

    func add(_ name: String) {
        names.append(name)
        count += 1
    }
}

func follow(_ c: Counter) -> [String] {
    var seen: [String] = []
    let changes = c.objectWillChange.sink { seen.append("change") }
    let counts = c.$count.sink { seen.append("count \($0)") }
    c.add("a")
    c.count = 5
    c.note = "n"
    changes.cancel()
    c.count = 7
    counts.cancel()
    c.count = 9
    seen.append("\(c.count) \(c.names) \(c.note ?? "-")")
    return seen
}
