func lines(of book: Gradebook) -> [String] {
    var result: [String] = ["\(book.course) \(book.order.count) \(book.changes)"]
    for student in book.order {
        let total = book.total(for: student) ?? -1
        let count = book.scores[student]?.count ?? 0
        result.append("\(student): \(count) scores, \(total)")
    }
    return result
}

func curve(_ book: Gradebook, by points: Int) {
    for student in book.order {
        guard var list = book.scores[student] else { continue }
        for index in list.indices {
            list[index] += points
        }
        book.scores[student] = list
    }
    book.bonus[0] = Double(points)
    book.bonus.append(-2.5)
}
