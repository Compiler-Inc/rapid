final class Channel<Element> {
    var count = 0
    var latest: Element?

    static func open() -> (Channel<Element>, (Element) -> Void) {
        let channel = Channel<Element>()
        return (channel, { value in
            channel.latest = value
            channel.count += 1
        })
    }
}

func echo<Value>(_ value: Value) -> ((), (Value) -> Value) {
    ((), { $0 })
}
