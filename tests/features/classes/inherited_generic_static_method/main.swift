class Base<F, T> {
    let value: T
    init(_ value: T) { self.value = value }
}

enum Tag {}
final class Wrapper<T>: Base<Tag, T> {}

extension Base where F == Tag {
    static func make(_ value: T) -> Base<F, T> { Base(value) }
}

func check<T>(_ value: T, _ predicate: (T) -> Bool) -> Base<Tag, Bool> {
    return Wrapper.make(predicate(value))
}

print(check(4) { $0 < 6 }.value)
print(Wrapper.make(9).value)
