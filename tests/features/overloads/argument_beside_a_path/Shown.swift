// The type of a literal is said by the argument beside it, whatever the place around the calls takes.
protocol Shown { var text: String { get } }

struct Sizes {
    var scale: Double = 1
    var count: Float = 2
    var name: Character = "x"
}

struct Box<V> { let v: V }
final class Held<V> { init(_ v: V) {} }

struct With<Inner, Value>: Shown {
    let inner: Inner, value: Value
    var text: String { "\(Value.self) \(value)" }
    func with<V>(_ path: WritableKeyPath<Sizes, V>, _ value: V) -> With<Self, V> { With<Self, V>(inner: self, value: value) }
    func hidden<V>(_ path: KeyPath<Sizes, V>, _ value: V) -> some Shown { With<Self, V>(inner: self, value: value) }
    func boxed<V>(_ box: Box<V>, _ value: V) -> some Shown { With<Self, V>(inner: self, value: value) }
    func held<V>(_ box: Held<V>, _ value: V) -> some Shown { With<Self, V>(inner: self, value: value) }
}

extension Shown {
    func more() -> some Shown { With(inner: self, value: text + "!") }
}

func shown() -> [any Shown] {
    let start = With(inner: 0, value: 0)
    let box = Box(v: 2.5), held = Held(Float(1))
    let a: any Shown = start.with(\.scale, 3).more()
    let b: any Shown = start.hidden(\.count, 3).more()
    let c: any Shown = start.hidden(\.name, "y").more()
    let d: any Shown = start.boxed(box, 3).more()
    let e: any Shown = start.held(held, 3).more()
    return [a, b, c, d, e]
}

func wide() -> [Any] {
    let start = With(inner: 0, value: 0)
    let a: Any = start.with(\.scale, 3).value
    let b: Any = start.with(\.count, 4)
    return [type(of: a), type(of: b)]
}
