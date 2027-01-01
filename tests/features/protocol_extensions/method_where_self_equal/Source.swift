protocol ItemSource {
    func label() -> String
}

struct FixedItem: ItemSource {
    let value: Int
    init(value: Int) { self.value = value }
    func label() -> String { "fixed:\(value)" }
}

struct WrappedItem<T>: ItemSource {
    let value: T
    init(value: T) { self.value = value }
    func label() -> String { "wrap:\(value)" }
}

extension ItemSource {
    static func fixed(_ value: Int) -> Self where Self == FixedItem {
        return FixedItem(value: value)
    }

    static func fixedInit(_ value: Int) -> Self where Self == FixedItem {
        return .init(value: value)
    }

    static func wrapped<T>(_ value: T) -> Self where Self == WrappedItem<T> {
        return .init(value: value)
    }
}

func render<S: ItemSource>(_ source: S) -> String {
    source.label()
}
