struct Stack<Item> {
    var items: [Item]
    init() { items = [] }
    init(_ items: [Item]) { self.items = items }
    init(room: Int) { items = []; items.reserveCapacity(room) }
    func top(_ count: Int) -> Stack<Item> {
        if count == 0 { return Stack() }
        var part = Stack(room: count)
        for item in items.suffix(count) { part.items.append(item) }
        return part
    }
    static func one(_ item: Item) -> Stack { let made = Stack([item]); return made }
    func both() -> (Stack, [Stack]) { let make = { Stack(items) }; return (make(), [Stack(), make()]) }
    func texts() -> Stack<String> { Stack<String>(items.map { "\($0)" }) }
    struct Cursor { var at: Int; func start() -> Stack { let none = Stack(room: at); return none } }
}
extension Stack { func reversed() -> Stack { let turned = Stack(items.reversed()); return turned } }
extension Stack where Item == Int { func doubled() -> Stack { let twice = Stack(items.map { $0 * 2 }); return twice } }
