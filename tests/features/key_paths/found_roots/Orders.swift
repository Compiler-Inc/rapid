struct Order<Item> {
    let text: String
    init<Value: Comparable>(_ path: KeyPath<Item, Value>, reversed: Bool = false) {
        text = "\(Item.self) by \(Value.self)\(reversed ? " reversed" : "")"
    }
    init<Value: Comparable>(_ path: KeyPath<Item, Value?>, reversed: Bool = false) {
        text = "\(Item.self) by \(Value.self) or nothing\(reversed ? " reversed" : "")"
    }
}

struct Source<Item> {
    let kind: String
}

struct Walk { var start = 1; var pace: Double? = nil }
struct Sleep { var start = 1; var depth = 2.5 }

extension Source where Item == Walk {
    static func walks(_ kind: String, limit: Int? = nil) -> Source<Walk> { Source<Walk>(kind: kind) }
}

extension Source where Item == Sleep {
    static func sleep(_ kind: String) -> Source<Sleep> { Source<Sleep>(kind: kind) }
}

/// What the items are is said by `sources`, and the orders name members of them.
struct Query<Item> {
    let text: String
    init(orders: [Order<Item>] = [], sources: [Source<Item>], limit: Int? = nil) {
        text = "\(Item.self) \(sources.map(\.kind)) \(orders.map(\.text))"
    }
}

func ask() {
    print(Query(orders: [Order(\.start, reversed: true)], sources: [.walks("run")], limit: 1).text)
    print(Query(orders: [.init(\.depth), Order(\.start)], sources: [.sleep("nap"), .sleep("night")]).text)
    print(Query(orders: [Order(\.pace)], sources: [.walks("hike", limit: 2)]).text)
}
