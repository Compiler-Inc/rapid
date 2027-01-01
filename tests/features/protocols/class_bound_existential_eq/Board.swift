import Foundation

protocol Entry where Self: NSObject {
    var label: String { get }
}

class Item: NSObject, Entry {
    let label: String
    init(_ label: String) {
        self.label = label
        super.init()
    }
    func sameAs(_ other: Entry) -> Bool {
        return other == self
    }
}

class Board: NSObject {
    var entries: [Entry] = []
    var active: Entry?
    func findMatch() -> String {
        if let current = active {
            for entry in entries {
                if entry == current { return entry.label }
            }
        }
        return "none"
    }
    func isActive(_ item: Item) -> Bool {
        return item == active
    }
    func activeMatches(_ item: Item) -> Bool {
        return active == item
    }
}
