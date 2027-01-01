enum Namespace {}
extension Namespace {
    struct Bag {}
}

typealias Container = Namespace.Bag
extension Namespace.Bag {
    @propertyWrapper
    struct Field<T> {
        var wrappedValue: T
        var projectedValue: T { wrappedValue }
    }
}

enum Outer {
    typealias Inner = Container
}

struct Entry {
    @Container.Field var number = 41
    @Outer.Inner.Field var letter = "A"
}

var entry = Entry()
entry.number += 1
print(entry.$number)
print(entry.$letter)
