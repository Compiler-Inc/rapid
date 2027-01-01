struct Token: ~Copyable {
    var number: Int
    deinit { print("destroy", number) }
}

func inspect<T: ~Copyable>(_ values: UnsafeBufferPointer<T>, _ read: (borrowing T) -> Int) -> Int {
    read(values[0])
}

extension UnsafeMutableBufferPointer where Element: ~Copyable {
    func inspectFirst(_ read: (borrowing Element) -> Int) -> Int {
        read(self[0])
    }
}

extension UnsafeMutableBufferPointer {
    func copyFirst(to target: UnsafeMutablePointer<Element>) {
        target.initialize(from: baseAddress!, count: 1)
    }
}

func check() {
    let slot = UnsafeMutablePointer<Token>.allocate(capacity: 1)
    slot.initialize(to: Token(number: 17))
    let values = UnsafeMutableBufferPointer(start: slot, count: 1)
    let readOnly = UnsafeBufferPointer(values)
    print(inspect(readOnly) { $0.number })
    print(values.inspectFirst { $0.number + 1 })
    print(readOnly[0].number)
    slot.deinitialize(count: 1)
    slot.deallocate()

    let pair = UnsafeMutablePointer<Int>.allocate(capacity: 2)
    pair.initialize(to: 9)
    let buffer = UnsafeMutableBufferPointer(start: pair, count: 2)
    buffer.copyFirst(to: pair + 1)
    buffer[0] = 4
    print(buffer[0], buffer[1])
    pair.deinitialize(count: 2)
    pair.deallocate()
}

check()
