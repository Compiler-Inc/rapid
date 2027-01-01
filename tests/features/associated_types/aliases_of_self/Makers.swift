struct Counter: Maker {
    final class Helper { var count = 0 }
    var start: Int
    func makeHelper() -> Helper { Helper() }
    func make(_ context: Context) -> String {
        context.helper.count += start
        context.helper.count += context.maker.start
        return "\(context.helper.count) \(note(context)) \(all([self, self]))"
    }
    func note(_ context: MakerContext<Counter>) -> String { "start \(context.maker.start)" }
    func all(_ many: Many) -> Int { many.map(\.start).reduce(0, +) }
}

struct Wrapped<Value>: Maker {
    typealias Helper = [Value]
    var value: Value
    func makeHelper() -> [Value] { [value] }
    func make(_ context: Context) -> String { "\(first(of: context)) \(Inner().last(context))" }
    func first(of context: Context) -> Value { context.helper[0] }
    struct Inner {
        func last(_ context: Context) -> Value { context.helper[context.helper.count - 1] }
    }
}

extension Counter {
    func again(_ context: Context) -> Int { context.helper.count * 10 }
}
