class BaseItem {}
class ItemOf<T: Equatable>: BaseItem {
    let val: T
    init(_ val: T) { self.val = val }
}

class Store {
    func item<T: Equatable>(key: String) -> ItemOf<T>? {
        return ("hello" as? T).map { ItemOf($0) }
    }
    func item(key: String) -> BaseItem? { return nil }
}

func pick<T: Equatable>(_ first: ItemOf<T>?, _ store: Store?) -> ItemOf<T> {
    let chosen: ItemOf<T> = first ?? store!.item(key: "k")!
    return chosen
}

let s = Store()
let got: ItemOf<String> = pick(nil, s)
print(got.val)
