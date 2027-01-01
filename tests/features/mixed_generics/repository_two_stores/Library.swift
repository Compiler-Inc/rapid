struct Book: Record {
    let id: Int
    var title: String
    var rating: Double?
    var isArchived = false
}

struct Librarian {
    let store: any Repository<Book>

    func rename(_ id: Int, to title: String) -> String {
        guard var book = store.find(id) else {
            return "no book \(id)"
        }
        book.title = title
        return store.save(book) ? "renamed \(id)" : "unchanged \(id)"
    }

    func titles() -> [String] {
        return store.active.map { $0.title }
    }
}

func copyAll<Item>(from source: some Repository<Item>, to target: some Repository<Item>) -> Int {
    var changed = 0
    for item in source.all where target.save(item) {
        changed += 1
    }
    return changed
}
