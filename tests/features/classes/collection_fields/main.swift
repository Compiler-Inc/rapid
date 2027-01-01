let book = Gradebook(course: "biology")
print(lines(of: book))
book.add(81, for: "mira")
book.add(64, for: "tomas")
book.add(-7, for: "mira")
let before = book.scores["mira"] ?? []
for line in lines(of: book) { print(line) }
curve(book, by: 10)
for line in lines(of: book) { print(line) }
print(before, book.scores["mira"] ?? [])
print(book.bonus)
print(book.remove("mira") ?? [], book.remove("nobody") == nil)
print(book.order, book.scores.count, book.changes, book.total(for: "mira") == nil)
