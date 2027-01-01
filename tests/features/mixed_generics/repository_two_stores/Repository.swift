protocol Record: Identifiable, Equatable where ID == Int {
    var isArchived: Bool { get }
}

protocol Repository<Item> {
    associatedtype Item: Record
    var all: [Item] { get }
    func find(_ id: Int) -> Item?
    @discardableResult
    func save(_ item: Item) -> Bool
}

extension Repository {
    func find(_ id: Int) -> Item? {
        return all.first { $0.id == id }
    }

    var active: [Item] {
        return all.filter { !$0.isArchived }
    }
}

final class ListStore<Item: Record>: Repository {
    private(set) var all: [Item] = []

    @discardableResult
    func save(_ item: Item) -> Bool {
        if let index = all.firstIndex(where: { $0.id == item.id }) {
            let changed = all[index] != item
            all[index] = item
            return changed
        }
        all.append(item)
        return true
    }
}

final class KeyedStore<Item: Record>: Repository {
    private var items: [Int: Item] = [:]
    private(set) var lookups = 0

    var all: [Item] {
        return items.values.sorted { $0.id < $1.id }
    }

    func find(_ id: Int) -> Item? {
        lookups += 1
        return items[id]
    }

    @discardableResult
    func save(_ item: Item) -> Bool {
        let old = items.updateValue(item, forKey: item.id)
        return old != item
    }
}
