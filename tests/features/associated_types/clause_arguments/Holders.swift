protocol Holder<Item> {
    associatedtype Item = String
    func weight() -> Int
}

protocol Pairing<First, Second> {
    associatedtype First
    associatedtype Second
}

protocol Kind<Name> {
    associatedtype Name
    func name() -> Name
}

extension Kind<Int> {
    func name() -> Int { 9 }
}

extension Kind<String> {
    func name() -> String { "nine" }
}

protocol Counter: Holder<Int> {}

protocol Narrow where Self: Holder<Int8> {}

protocol Tagged<Item>: Holder {
    associatedtype Tag
}

typealias Shorts = Holder<Int16>

func item<T: Holder>(_ value: T) -> String {
    "\(T.Item.self) \(MemoryLayout<T.Item>.size)"
}

func parts<T: Pairing>(_ value: T) -> String {
    "\(T.First.self) \(T.Second.self)"
}

func called<T: Kind>(_ value: T) -> String {
    "\(value.name())"
}

func next<T: Counter>(_ value: T, _ item: T.Item) -> Int {
    item + value.weight()
}

func opened(_ value: any Holder<Int>) -> String {
    item(value)
}
