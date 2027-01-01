protocol HolderProtocol {
    associatedtype Item
    mutating func take() -> Item?
}

final class Cell<T> {
    var value: T
    init(_ value: T) { self.value = value }
}

struct Handle<T> {
    let cell: Cell<T>
}

struct Wrapper<T> {
    let handle: Handle<T>
}

struct Store<H: HolderProtocol>: HolderProtocol {
    typealias Item = H.Item
    var inner: H
    mutating func take() -> Item? { inner.take() }
}

struct SimpleHolder<Item>: HolderProtocol {
    var item: Item?
    mutating func take() -> Item? {
        defer { item = nil }
        return item
    }
}

struct Machine<H: HolderProtocol> {
    enum Step {
        case ready(H.Item)
        case empty
        case closed
        case failed
    }
    var holder: H
    var state: Int = 0

    mutating func next() -> Step {
        if state == 1 { return .empty }
        if state == 2 { return .closed }
        if state == 3 { return .failed }
        guard let item = holder.take() else { return .empty }
        return .ready(item)
    }
}

func run<T>(_ value: T, toInt: (T) -> Int) -> Int {
    var m1 = Machine(holder: Store(inner: SimpleHolder(item: Handle(cell: Cell(value)))))
    var m2 = Machine(holder: Store(inner: SimpleHolder(item: Wrapper(handle: Handle(cell: Cell(value))))))
    var total = 0
    switch m1.next() {
    case .ready(let h): total += toInt(h.cell.value)
    case .empty: total += 100
    case .closed: total += 200
    case .failed: total += 300
    }
    switch m2.next() {
    case .ready(let w): total += toInt(w.handle.cell.value) * 10
    case .empty: total += 1000
    case .closed: total += 2000
    case .failed: total += 3000
    }
    m1.state = 2
    switch m1.next() {
    case .ready: total += 1
    case .empty: total += 2
    case .closed: total += 3
    case .failed: total += 4
    }
    return total
}

print(run(7, toInt: { $0 }))
