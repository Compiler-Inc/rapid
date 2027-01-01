@available(macOS 26.0, iOS 26.0, *)
struct Context: Sendable {
    let label: String
    let factor: Int
}

@available(macOS 26.0, iOS 26.0, *)
struct Cursor: ~Escapable, Sendable {
    let offset: Int
    let context: Context

    @_lifetime(borrow context)
    init(offset: Int, context: borrowing Context) {
        self.offset = offset
        self.context = context
    }

    var score: Int {
        offset * context.factor + context.label.utf8.count
    }
}

@available(macOS 26.0, iOS 26.0, *)
struct CursorView: ~Escapable, Sendable {
    let producer: Cursor

    @_lifetime(borrow producer)
    init(_ producer: borrowing Cursor) {
        self.producer = producer
    }

    var total: Int {
        producer.score + 1
    }
}

@available(macOS 26.0, iOS 26.0, *)
func checkBorrowedInit() -> String {
    let ctx = Context(label: "abc", factor: 4)
    let cursor = Cursor(offset: 5, context: ctx)
    let view = CursorView(cursor)
    return "\(cursor.score),\(view.total)"
}
