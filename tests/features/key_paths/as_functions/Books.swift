struct Book {
    var lent: Bool
    var title: String
    var pages: Int
    var price: Double
    var editor: String?
}

func titles(_ books: [Book]) -> [String] {
    return books.map(\.title)
}

func lentTitles(_ books: [Book]) -> [String] {
    return books.filter(\.lent).map(\.title)
}

func editors(_ books: [Book]) -> [String] {
    return books.compactMap(\.editor)
}

func cheapFirst(_ books: [Book]) -> [Book] {
    return books.sorted(by: \.price)
}

func apply(_ transform: (Book) -> Int, to books: [Book]) -> [Int] {
    return books.map(transform)
}
