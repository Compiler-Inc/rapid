struct Book {
    var title: String
    var lent = false
    var pages: Int = 3 + 4
    let kind = "paper"
    var tags: [String] = ["new"]
    var note: String?
    var shelf: Int??
}

struct Box<Item> {
    var item: Item
    var count = 1
    var more: [Item] = []
    var spare: Item?
}

func describe(_ b: Book) -> String {
    "\(b.title) \(b.lent) \(b.pages) \(b.kind) \(b.tags) \(b.note ?? "-") \(b.shelf == nil)"
}

func describe<T>(_ b: Box<T>) -> String { "\(b.item) \(b.count) \(b.more) \(b.spare == nil)" }

func local() -> String { describe(Book(title: "a")) + " | " + describe(Box(item: 3)) }
