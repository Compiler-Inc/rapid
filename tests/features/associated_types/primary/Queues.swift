protocol Queue<Element> {
    associatedtype Element
    var count: Int { get }
    mutating func push(_ element: Element)
    mutating func pop() -> Element?
}

struct Fifo<Element>: Queue {
    private var storage: [Element] = []
    var count: Int { return storage.count }

    init() {}

    mutating func push(_ element: Element) {
        storage.append(element)
    }

    mutating func pop() -> Element? {
        return storage.isEmpty ? nil : storage.removeFirst()
    }
}

struct TallStack: Queue {
    var tallest = -1
    private var storage: [Int] = []
    var count: Int { return storage.count }

    init() {}

    mutating func push(_ element: Int) {
        tallest = max(tallest, element)
        storage.append(element)
    }

    mutating func pop() -> Int? {
        return storage.popLast()
    }
}
