final class Stack<Element> {
    let name: String
    private var items: [Element]
    private(set) var peak = 0

    init(name: String, items: [Element] = []) {
        self.name = name
        self.items = items
        self.peak = items.count
    }

    deinit {
        print("stack \(name) dropped with \(items.count)")
    }

    var top: Element? {
        return items.last
    }

    func push(_ item: Element) {
        items.append(item)
        if items.count > peak {
            peak = items.count
        }
    }

    @discardableResult
    func pop() -> Element? {
        return items.popLast()
    }
}
