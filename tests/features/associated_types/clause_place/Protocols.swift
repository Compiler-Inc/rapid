protocol Holder<Item> {
    associatedtype Item = String
}

protocol First<Item>: Holder {}
protocol Second<Item>: Holder {}

protocol Other {
    associatedtype Item = Bool
}

func item<T: Holder>(_ value: T) -> String { "\(T.Item.self)" }
func first<T: First>(_ value: T) -> String { "\(T.Item.self)" }
func other<T: Other>(_ value: T) -> String { "\(T.Item.self)" }
