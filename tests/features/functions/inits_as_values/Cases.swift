let makeItem: @Sendable (String) -> Item = Item.text

func items(_ texts: [String]) -> [Item] { texts.map(Item.text) + [(1, 2)].map(Item.pair) }

func describe(_ item: Item) -> String {
    switch item {
    case .text(let t): t
    case .pair(let a, let b): "\(a)-\(b)"
    case .none: "none"
    }
}
