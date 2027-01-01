let log = DropLog()
let loader = PageLoader()
loader.cache.observer = log
let requests: [(Shelf, Int8)] = [
    (.fiction, 4), (.numbered(12), 4), (.fiction, 4), (.numbered(13), 4), (.fiction, 4), (.fiction, -9),
]
for (shelf, page) in requests {
    do {
        print(try loader.load(shelf, page: page), loader.cache.misses)
    } catch PageError.missing(let number) {
        print("missing", number, loader.cache.misses)
    }
}
print(log.lines)
print(loader.cache[CacheKey(owner: .numbered(12), page: 4)] ?? "gone")
print(loader.cache.largest ?? "nothing")
let squares = Cache<Int, Int>(capacity: 10)
print([5, -8, 5].map { number in squares.value(for: number) { $0 * $0 } }, squares.misses, squares.largest ?? 0)
