protocol Bin {
    associatedtype Item
    var items: [Item] { get }
    var title: String { get }
}

extension Bin {
    var summary: String {
        return "\(title) holds \(items.count)"
    }
}

extension Bin where Item == Int {
    var total: Int {
        var result = 0
        for item in items {
            result += item
        }
        return result
    }
}

extension Bin where Item: Comparable {
    func smallest(or fallback: Item) -> Item {
        var best = fallback
        for item in items where item < best {
            best = item
        }
        return best
    }
}
