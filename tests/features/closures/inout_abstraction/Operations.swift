enum Stop: Error { case here }

func changed<T>(_ input: T, _ edit: (inout T) throws -> Void) -> T {
    var value = input
    do { try edit(&value) } catch { }
    return value
}

func paired<T>(_ x: T, _ y: T, _ edit: (inout T, inout T) -> Void, _ read: (T) -> Int) -> Int {
    var a = x
    var b = y
    edit(&a, &b)
    return read(a) * 100 + read(b)
}

protocol Adjustment {
    associatedtype Item
    static func edit(_ item: inout Item, step: Int)
}

func adjusted<E: Adjustment>(_ type: E.Type, _ x: E.Item, step: Int) -> E.Item {
    var item = x
    E.edit(&item, step: step)
    return item
}
