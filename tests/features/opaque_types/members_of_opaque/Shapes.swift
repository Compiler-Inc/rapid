protocol Maker {
    associatedtype Made
    func make() -> Made
}

struct One<Value>: Maker {
    let value: Value
    func make() -> Value { value }
}

struct Two<Left: Maker, Right: Maker>: Maker {
    let left: Left, right: Right
    func make() -> (Left.Made, Right.Made) { (left.make(), right.make()) }
}

func one(_ text: String) -> some Maker { One(value: text) }
func two(_ number: Int) -> some Maker { Two(left: one("n"), right: One(value: number)) }

struct Source<Value> {
    let value: Value
    func changed<Other>(_ change: @escaping (Value) -> Other) -> some Sequence<Other> { [value].lazy.map(change) }
    func twice() -> (some Collection<Value>)? { [value, value] }
}
