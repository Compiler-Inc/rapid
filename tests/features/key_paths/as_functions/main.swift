let books = [
    Book(lent: true, title: "rivers", pages: 320, price: 12.5, editor: "vik"),
    Book(lent: false, title: "maps", pages: 48, price: 30),
    Book(lent: true, title: "a history of knots", pages: 1001, price: -1, editor: "sol"),
]
print(titles(books), lentTitles(books), editors(books))
print(titles(cheapFirst(books)))
print(titles(books.sorted(by: \.title)), titles(books.sorted(by: \.pages, descending: true)))
print(apply(\.pages, to: books), apply(\.title.count, to: books))
print(books.total(\.pages))
