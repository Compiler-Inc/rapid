import Synchronization

struct State {
    var count: Int
    var label: String
    var note: String?
}

struct Box<T> {
    var value: T
}

class Base {
    var tag: Int
    init(_ tag: Int) { self.tag = tag }
}

final class Sub: Base {
    var extra: Int
    init(_ tag: Int, _ extra: Int) {
        self.extra = extra
        super.init(tag)
    }
}

func withState<R, E: Error>(_ s: inout State, _ body: (inout sending State) throws(E) -> sending R) throws(E) -> sending R {
    try body(&s)
}

func withPlainInout<R>(_ s: inout State, _ body: (inout State) -> R) -> R {
    body(&s)
}

func withSub<R>(_ s: inout sending Sub, _ body: (inout sending Sub) -> sending R) -> sending R {
    body(&s)
}

func withOpt<R>(_ s: inout State, _ body: ((inout sending State) -> sending R)?) -> sending R? {
    body?(&s)
}

func withBox<T, R>(_ b: inout sending Box<T>, _ body: (inout sending Box<T>) -> sending R) -> sending R {
    body(&b)
}

func readCount(_ s: inout State) -> sending Int { s.count * 10 }
func readLabel(_ s: inout sending State) -> sending String { s.label }
