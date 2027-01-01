final class Marker {
    let value: Int

    init(_ value: Int) { self.value = value }

    func nested() -> () -> () -> Int {
        { [weak self] in
            { [weak self] in self?.value ?? -1 }
        }
    }
}

func snapshot(_ first: Marker, _ second: Marker) -> () -> Int {
    weak var current = first
    let read = { [weak current] in current?.value ?? -1 }
    current = second
    print("changed", current?.value ?? -1)
    return read
}

final class Holder {
    weak var current: Marker?

    func reader() -> () -> Int {
        { [weak current] in current?.value ?? -1 }
    }
}

func pin(_ first: Marker) -> () -> Int {
    weak let current = first
    return { [current] in current?.value ?? -1 }
}

func borrowed(_ first: Marker) -> () -> Int {
    unowned let current = first
    return { [unowned current] in current.value }
}

func unchecked(_ first: Marker) -> () -> Int {
    unowned(unsafe) let current = first
    return { [unowned(unsafe) current] in current.value }
}
