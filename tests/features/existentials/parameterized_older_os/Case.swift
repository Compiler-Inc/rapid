protocol Producer<Element> {
    associatedtype Element
    func produce() -> Element
}

struct IntProducer: Producer {
    let value: Int
    func produce() -> Int { value }
}

struct Holder {
    var source: any Producer<Int>
}

func read(_ source: any Producer<Int>) -> Int {
    source.produce()
}

func run() -> Int {
    let holder = Holder(source: IntProducer(value: 42))
    return read(holder.source)
}
