func exercise(_ cache: Cache) {
    var evicted: [String] = []
    cache.onEvict = { key, value in evicted.append("\(key)=\(value)") }
    for word in ["fir", "maple", "oak", "fir", "elder", "maple", "fir", "fir"] {
        let value = cache.value(for: word) {
            print("make \(word)")
            return Double(word.count) * 1.5
        }
        print(word, value, cache.keys)
    }
    print(evicted, cache.hits, cache.misses)
    cache.onEvict = nil
}

if let cache = Cache(capacity: 3) { exercise(cache) }
if let tiny = Cache(capacity: 1) { exercise(tiny) }
print(Cache(capacity: 0) == nil, Cache(capacity: -4) == nil)
