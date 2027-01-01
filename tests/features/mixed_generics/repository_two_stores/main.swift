let list = ListStore<Book>()
let keyed = KeyedStore<Book>()
for book in [
    Book(id: 30, title: "tides", rating: 4.5),
    Book(id: -2, title: "a history of small bridges", rating: nil),
    Book(id: 11, title: "ferns", rating: 2, isArchived: true),
] {
    list.save(book)
}
print(copyAll(from: list, to: keyed), copyAll(from: list, to: keyed))
for store in [list, keyed] as [any Repository<Book>] {
    let librarian = Librarian(store: store)
    print(librarian.titles())
    print(librarian.rename(30, to: "high tides"), librarian.rename(30, to: "high tides"))
    print(librarian.rename(99, to: "missing"), librarian.titles())
}
print(keyed.lookups, keyed.find(30)?.rating ?? 0, list.find(-2)?.rating ?? -1)
