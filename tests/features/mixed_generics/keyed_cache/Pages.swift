enum Shelf: Hashable {
    case fiction
    case numbered(Int)
}

enum PageError: Error {
    case missing(Int8)
}

final class DropLog: CacheObserver {
    private(set) var lines: [String] = []

    func cacheDropped(_ description: String) {
        lines.append("dropped " + description)
    }
}

struct PageLoader {
    let cache = Cache<CacheKey<Shelf>, String>(capacity: 2)

    func load(_ shelf: Shelf, page: Int8) throws -> String {
        return try cache.value(for: CacheKey(owner: shelf, page: page)) { key in
            if key.page < 0 {
                throw PageError.missing(key.page)
            }
            switch key.owner {
            case .fiction:
                return "fiction page \(key.page)"
            case .numbered(let number):
                return "shelf \(number) page \(key.page)"
            }
        }
    }
}
