class Channel {
    typealias Receiver = (Channel) -> Void
    typealias Start = () throws -> Void
    var count = 0

    init(_ receive: @escaping Receiver) {
        count = 1
        receive(self)
    }
    init(_ start: @escaping Start) {
        count = 2
        try! start()
    }
}

class Ready: Channel {
    override init(_ start: @escaping Start) {
        super.init(start)
        count += 3
    }
}

class Buffer<Element>: Channel {
    var values: [Element] = []
    override init(_ receive: @escaping (Buffer<Element>) -> Void) {
        super.init { _ in }
        receive(self)
    }
}

class Reader {
    init(_ read: @escaping (String) -> Void) { read("text") }
    init(_ read: @escaping (Int) -> Void) { read(8) }
}
class NumberReader: Reader {
    override init(_ read: @escaping (Int) -> Void) { super.init(read) }
}
