final class BufferBox {
    var log: [Int] = []
    func withToken<R>(_ body: (Int) -> R) -> R { body(7) }
    func release(_ value: Int) { log.append(value) }
    deinit {
        return self.withToken {
            self.release($0)
        }
    }
}

func run() {
    var sum = 0
    do {
        let box = BufferBox()
        box.release(3)
        sum = box.log.reduce(0, +)
    }
    print(sum)
}
