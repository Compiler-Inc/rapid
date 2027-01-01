final class Item {}
struct ItemBox { let item: Item; init(_ item: Item) { self.item = item } }
func badClass(_ c: borrowing Item) -> ItemBox { ItemBox(c) }
