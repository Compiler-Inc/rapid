import Foundation

struct Book: Sendable {
    var title: String
    var pages: Int
    var note: String?
    var tags: [String]
}

let shelf = [
    Book(title: "Alps", pages: 120, note: nil, tags: ["map", "snow"]),
    Book(title: "Baltic", pages: 80, note: "", tags: ["sea"]),
    Book(title: "Crete", pages: 300, note: "lent", tags: []),
]

func titles(_ p: Predicate<Book>) throws -> String {
    try shelf.filter(p).map(\.title).joined(separator: " ")
}
