final class Page {
    let number: Int
    init(_ number: Int) { self.number = number; print("open", number) }
    deinit { print("close", number) }
}

struct Book { var page: Page? }

func now(_ test: () -> String, _ step: Int) { print("now", test(), step) }
func later(_ test: @escaping () -> String, _ step: Int) { print("later", test(), step) }

func closing() {
    var book = Book(page: Page(1))
    func close(_ step: Int) -> Int { book.page = nil; return step }
    now({ [weak page = book.page] in page.map { "\($0.number)" } ?? "gone" }, close(1))
    book.page = Page(2)
    later({ [weak page = book.page] in page.map { "\($0.number)" } ?? "gone" }, close(2))
    book.page = Page(3)
    now({ [page = book.page] in page.map { "\($0.number)" } ?? "gone" }, close(3))
}

func unheld() {
    now({ [weak page = Page(4), number = Page(5).number] in "\(page == nil) \(number)" }, 4)
    let kept = Page(6)
    later({ [unowned kept] in "\(kept.number)" }, 5)
    let made = { [weak page = Page(7)] in page == nil }
    print("made", made())
}
