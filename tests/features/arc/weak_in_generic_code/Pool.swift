protocol Labelled {
    var label: String { get }
}

/* The reference and two witness tables lie in the storage. */
struct Both {
    weak var item: (any Counter & Labelled)?
    var after = 7
}

final class Coin: Counter, Labelled {
    var count: Int
    var label: String { "coin \(count)" }
    init(_ count: Int) { self.count = count }
}

final class Purse {
    var coin: Coin? = Coin(3)
    var both = Both()
}

func labels(_ list: [Both]) -> [String] { list.map { "\($0.item?.label ?? "none") \($0.after)" } }
