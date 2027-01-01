protocol Shape { init() }
protocol Holder<Item> { associatedtype Item }

struct Square: Shape {}
struct Circle: Shape {}

struct Box<Item>: Holder {
    struct Lid { var open = false }
    struct Label<Text> { var text: Text }
    typealias Items = [Item]
    typealias Pair<Other> = (Item, Other)
}

typealias Swapped<Value, Key: Hashable> = Dictionary<Key, Value>
typealias Boxed<T> = Box<[T]>
typealias AnyShape = any Shape
typealias Action = () -> Void
typealias Reader = (__shared String) -> Void
typealias Borrower = (borrowing String) -> Void

func name<T>(_ type: T.Type) -> String {
    return String(reflecting: type)
}

func inside<T: Hashable>(_ value: T) -> [String] {
    return [name([T].self), name(T?.self), name((T, Int).self), name([T: Box<T>].self), name(((T) -> T).self), name(Swapped<Int, T>.self)]
}

func elements<C: Collection>(_ values: C) -> [String] {
    return [name(C.Element.self), name([C.Element].self), name(Box<C.Index>.Lid.self)]
}
