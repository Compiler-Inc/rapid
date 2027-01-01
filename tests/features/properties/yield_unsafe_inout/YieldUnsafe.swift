struct UnsafeBufferHandle<Element> {
    var buffer: UnsafeMutableBufferPointer<Element>

    init(_ buffer: UnsafeMutableBufferPointer<Element>) {
        self.buffer = buffer
    }

    subscript(index: Int) -> Element {
        get {
            unsafe buffer[index]
        }
        nonmutating _modify {
            yield unsafe &buffer[index]
        }
    }
}

struct Holder {
    var value: Int
    var asValue: Int {
        get { value }
        _modify {
            yield unsafe &value
        }
    }
}

func testUnsafeYield() -> (Int, Int, Int) {
    var items = [10, 20, 30]
    items.withUnsafeMutableBufferPointer { raw in
        let handle = UnsafeBufferHandle(raw)
        handle[1] += 5
        handle[2] *= 2
    }
    var holder = Holder(value: 7)
    holder.asValue += 35
    return (items[1], items[2], holder.value)
}
